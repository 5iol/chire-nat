// ChireNat Client - 商业化可靠性版本
//
// 架构说明（P1 改造）：
//  1. 数据面单线程化：隧道 SSL 与所有本地连接的收发全部在网络线程内完成，
//     移除线程池转发与 busy/needs_close/mutex 竞态补丁，消除数据串接与悬垂访问
//  2. 端到端背压链（与服务端 MSG_PAUSE/MSG_RESUME 协议配合）：
//     - g_send_buffer 高水位 -> 暂停读取全部本地连接（上行方向）
//     - lc->send_buffer 高水位 -> 发送 MSG_PAUSE，服务端暂停读对应用户连接
//     - 收到服务端 MSG_PAUSE -> 暂停读取对应本地连接（下行方向）
//  3. 控制消息（认证/心跳/ACK/CLOSE/PAUSE）独立缓冲区优先发送，不被大流量数据阻塞
//  4. connectLocal 非阻塞化 + getaddrinfo 域名解析，本地服务无响应不再阻塞心跳
//  5. connectServer 非阻塞化 + 超时控制
//
// P0 修复：
//  - 消息长度超限改为断开重连（原先直接退出进程）；统一上限 MAX_MESSAGE_LEN=2MB
//     （同时修复 BUF_SIZE=1MB 时 len=1MB+4 触发误判退出的边界 bug）
//  - g_running 使用 atomic（信号处理与托盘线程安全）
//  - SSL 证书校验（verify_cert=1 时固定 certs/server.crt 为信任锚）
//
// P2：
//  - 周期性运行统计日志（连接数、上下行流量）
//  - 优雅退出：所有路径通过 atomic g_running 停止

#include <iostream>
#include <cstring>
#include <string>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <vector>
#include <map>
#include <chrono>
#include <atomic>
#include <thread>
#include <csignal>

#include <chirenat/logger.h>

#ifdef _WIN32
    #define FD_SETSIZE 1024
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #pragma comment(lib, "ws2_32.lib")
    #pragma comment(lib, "crypt32.lib")
    typedef SOCKET socket_t;
    #define INVALID_SOCK INVALID_SOCKET
    #define SOCK_ERROR SOCKET_ERROR
    #define close_socket(s) closesocket(s)
    #define sleep_sec(s) Sleep((s)*1000)
    typedef int socklen_t;
#else
    #include <unistd.h>
    #include <fcntl.h>
    #include <signal.h>
    #include <sys/socket.h>
    #include <sys/select.h>
    #include <sys/types.h>
    #include <netdb.h>
    #include <netinet/in.h>
    #include <netinet/tcp.h>
    #include <arpa/inet.h>
    typedef int socket_t;
    #define INVALID_SOCK (-1)
    #define SOCK_ERROR (-1)
    #define close_socket(s) close(s)
    #define sleep_sec(s) sleep(s)
#endif

#include <chirenat/tray_icon.h>
#include <chirenat/openssl_compat.h>

#define HEARTBEAT_INTERVAL 3
#define RECONNECT_INTERVAL 3
#define DEFAULT_TIMEOUT 60
#define DEFAULT_BUF_SIZE 65536
#define MAX_BUF_SIZE 1048576
#define MIN_BUF_SIZE 4096
#define LOCAL_CONNECT_TIMEOUT 5       // 本地服务连接超时（秒）
#define TCP_CONNECT_TIMEOUT 5         // 连接服务端超时（秒）
#define SSL_HANDSHAKE_TIMEOUT 10      // SSL 握手超时（秒）
#define AUTH_TIMEOUT 30               // 认证超时（秒）
#define MSG_HEADER_SIZE 6
// P0: 双端统一消息上限，超过视为协议错误，断开重连而不是退出进程
#define MAX_MESSAGE_LEN (2 * 1024 * 1024)

enum MessageType {
    MSG_AUTH = 0x01,
    MSG_AUTH_ACK = 0x02,
    MSG_HEARTBEAT = 0x03,
    MSG_HEARTBEAT_ACK = 0x04,
    MSG_CONNECT = 0x05,
    MSG_CONNECT_ACK = 0x06,
    MSG_DATA = 0x07,
    MSG_CLOSE = 0x08,
    MSG_MAPPING_CONFIG = 0x09,
    MSG_PAUSE = 0x0A,       // 背压暂停：client->server 暂停读 user fd；server->client 暂停读本地服务
    MSG_RESUME = 0x0B       // 背压恢复
};

struct PortMapping {
    int public_port;
    int local_port;
    int timeout;
};

struct ServerMapping {
    int mapping_id;
    int tunnel_port;
    int local_port;
    std::string local_host;
    std::string protocol;
};

struct ClientConfig {
    std::string server_ip;
    int server_ctrl_port;
    std::string password;
    std::string auth_token;
    bool use_token_auth;
    std::vector<PortMapping> mappings;
    int heartbeat_interval;
    int reconnect_interval;
    bool verify_cert;
    int buf_size;
    size_t send_watermark;      // 高水位（字节）
    int connect_timeout;        // 本地服务连接超时
    LogConfig log_config;
};

struct Buffer {
    std::string data;
    size_t read_pos;

    Buffer() : read_pos(0) {}

    size_t size() const {
        return (read_pos >= data.size()) ? 0 : (data.size() - read_pos);
    }
    bool empty() const { return read_pos >= data.size(); }

    const char* c_str() const {
        if (read_pos >= data.size()) return "";
        return data.c_str() + read_pos;
    }

    void append(const char* src, size_t len) { data.append(src, len); }
    void append(const std::string& str) { data.append(str); }

    void consume(size_t len) {
        if (len > size()) {
            data.clear();
            read_pos = 0;
            return;
        }
        read_pos += len;
        if (read_pos >= data.size()) {
            data.clear();
            read_pos = 0;
        } else if (read_pos > data.size() / 2) {
            data = data.substr(read_pos);
            read_pos = 0;
        }
    }

    void clear() {
        data.clear();
        read_pos = 0;
    }

    std::string substr(size_t pos, size_t len) const {
        if (read_pos + pos >= data.size()) return "";
        size_t actual_len = (read_pos + pos + len > data.size()) ? (data.size() - read_pos - pos) : len;
        return data.substr(read_pos + pos, actual_len);
    }
};

// 本地连接状态机：CONNECTING -> CONNECTED
struct LocalConnection {
    socket_t fd = INVALID_SOCK;
    int conn_id = 0;
    int public_port = 0;
    int local_port = 0;
    std::string local_host;
    enum State { CONNECTING, CONNECTED } state = CONNECTING;
    uint64_t connect_start = 0;
    uint64_t last_active = 0;
    Buffer send_buffer;              // client -> 本地服务
    bool downstream_paused = false;  // 服务端请求暂停读取本地服务（用户消费慢）
    bool sent_up_pause = false;      // 已请求服务端暂停读取 user fd（本地服务消费慢）
    bool needs_close = false;
};

// ============================ 全局状态 ============================

static ClientConfig g_config;
static socket_t g_tunnel_fd = INVALID_SOCK;
static SSL* g_ssl = nullptr;
static SSL_CTX* g_ssl_ctx = nullptr;
static bool g_tcp_connected = false;
static bool g_ssl_connected = false;
static bool g_authenticated = false;
static uint64_t g_tcp_connect_start = 0;
static uint64_t g_ssl_connect_start = 0;
static uint64_t g_auth_sent_time = 0;
static std::map<int, LocalConnection*> g_local_conns;
static std::map<int, ServerMapping> g_server_mappings;
static Buffer g_ctrl_buffer;     // 控制消息（优先发送）
static Buffer g_send_buffer;     // 批量数据（本地 -> 服务端）
static Buffer g_recv_buffer;
static bool g_upload_paused = false;          // g_send_buffer 高水位，暂停读全部本地连接
static std::atomic<bool> g_need_heartbeat{ false };
static std::atomic<bool> g_running{ true };
static uint64_t g_stats_up = 0;
static uint64_t g_stats_down = 0;
Logger* g_logger = nullptr;
std::atomic<bool> g_log_enabled(false);
std::atomic<int> g_log_level(1);
[[maybe_unused]] TrayIcon* g_tray_icon = nullptr;

// ============================ 工具函数 ============================

uint64_t getTimestamp() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

uint64_t getTimestampMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

bool wouldBlock() {
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    // EINPROGRESS(115)：非阻塞 connect() 正在进行中（正常，非错误），
    // 需后续 select 等待可写 + getsockopt(SO_ERROR) 判断结果；
    // EAGAIN/EWOULDBLOCK：非阻塞 read/write 暂无数据/缓冲满
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
#endif
}

bool setNonBlock(socket_t fd) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(fd, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1) return false;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) != -1;
#endif
}

void trim(std::string& s) {
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [](int ch) {
        return !std::isspace(ch);
    }));
    s.erase(std::find_if(s.rbegin(), s.rend(), [](int ch) {
        return !std::isspace(ch);
    }).base(), s.end());
}

// 解析主机名为 IPv4 地址（支持 IP 与域名）
bool resolveHost(const std::string& host, uint32_t& out_addr) {
    std::string h = host.empty() ? "127.0.0.1" : host;
    if (h == "localhost") {
        out_addr = htonl(INADDR_LOOPBACK);
        return true;
    }
#ifdef _WIN32
    unsigned long ip = inet_addr(h.c_str());
    if (ip != INADDR_NONE) {
        out_addr = ip;
        return true;
    }
#else
    in_addr_t ip = inet_addr(h.c_str());
    if (ip != INADDR_NONE) {
        out_addr = ip;
        return true;
    }
#endif
    struct addrinfo hints, * res = nullptr;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(h.c_str(), nullptr, &hints, &res) != 0 || res == nullptr) {
        return false;
    }
    out_addr = ((struct sockaddr_in*)res->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
    return true;
}

// ============================ 配置 ============================

bool loadConfig(const std::string& filename) {
    // 默认值（P0: 不再注入 80/443 等危险默认端口映射）
    g_config.server_ip = "127.0.0.1";
    g_config.server_ctrl_port = 9000;
    g_config.password = "chirenat_pass";
    g_config.auth_token = "";
    g_config.use_token_auth = false;
    g_config.heartbeat_interval = HEARTBEAT_INTERVAL;
    g_config.reconnect_interval = RECONNECT_INTERVAL;
    g_config.verify_cert = false;
    g_config.buf_size = DEFAULT_BUF_SIZE;
    g_config.send_watermark = 8 * 1024 * 1024;
    g_config.connect_timeout = LOCAL_CONNECT_TIMEOUT;
    g_config.log_config.log_enable = true;
    g_config.log_config.log_level = LogLevel::INFO;
    g_config.log_config.log_path = "./log/";

    std::ifstream file(filename);
    if (!file.is_open()) {
        LOG_WARN_FMT_M(MOD_CLIENT_MAIN, "Config file not found: %s, using defaults (no port mappings)", filename.c_str());
        return false;
    }

    std::string line;
    while (std::getline(file, line)) {
        trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;

        size_t eq_pos = line.find('=');
        if (eq_pos == std::string::npos) continue;

        std::string key = line.substr(0, eq_pos);
        std::string value = line.substr(eq_pos + 1);
        // 去除行内注释（# 或 ; 之后的内容）
        size_t cmt_pos = value.find_first_of("#;");
        if (cmt_pos != std::string::npos) value = value.substr(0, cmt_pos);
        trim(key);
        trim(value);

        if (key == "SERVER_IP") {
            g_config.server_ip = value;
        } else if (key == "SERVER_CTRL_PORT") {
            g_config.server_ctrl_port = std::stoi(value);
        } else if (key == "PASSWORD") {
            g_config.password = value;
        } else if (key == "AUTH_TOKEN") {
            g_config.auth_token = value;
        } else if (key == "USE_TOKEN_AUTH") {
            g_config.use_token_auth = (value == "true" || value == "1");
        } else if (key == "HEARTBEAT_INTERVAL") {
            g_config.heartbeat_interval = std::stoi(value);
        } else if (key == "RECONNECT_INTERVAL") {
            g_config.reconnect_interval = std::stoi(value);
        } else if (key == "VERIFY_CERT") {
            g_config.verify_cert = (value == "true" || value == "1");
        } else if (key == "BUF_SIZE") {
            int buf = std::stoi(value);
            if (buf >= MIN_BUF_SIZE && buf <= MAX_BUF_SIZE) {
                g_config.buf_size = buf;
            } else if (buf < MIN_BUF_SIZE) {
                g_config.buf_size = MIN_BUF_SIZE;
            } else {
                g_config.buf_size = MAX_BUF_SIZE;
            }
        } else if (key == "SEND_WATERMARK_MB") {
            int mb = std::stoi(value);
            if (mb >= 1 && mb <= 256) g_config.send_watermark = (size_t)mb * 1024 * 1024;
        } else if (key == "CONNECT_TIMEOUT") {
            int t = std::stoi(value);
            if (t >= 2 && t <= 30) g_config.connect_timeout = t;
        } else if (key == "LOG_ENABLE") {
            g_config.log_config.log_enable = (value == "1" || value == "true");
        } else if (key == "LOG_LEVEL") {
            if (value == "DEBUG") g_config.log_config.log_level = LogLevel::DEBUG;
            else if (value == "INFO") g_config.log_config.log_level = LogLevel::INFO;
            else if (value == "WARN") g_config.log_config.log_level = LogLevel::WARN;
            else if (value == "ERROR") g_config.log_config.log_level = LogLevel::LOG_ERROR;
        } else if (key == "LOG_PATH") {
            g_config.log_config.log_path = value;
            if (!g_config.log_config.log_path.empty() && g_config.log_config.log_path.back() != '/') {
                g_config.log_config.log_path += '/';
            }
        } else if (key == "MAPPING") {
            size_t colon_pos1 = value.find(':');
            size_t colon_pos2 = value.find(':', colon_pos1 + 1);
            if (colon_pos1 != std::string::npos) {
                int public_port = std::stoi(value.substr(0, colon_pos1));
                int local_port = 8080;
                int timeout = DEFAULT_TIMEOUT;
                if (colon_pos2 != std::string::npos) {
                    local_port = std::stoi(value.substr(colon_pos1 + 1, colon_pos2 - colon_pos1 - 1));
                    timeout = std::stoi(value.substr(colon_pos2 + 1));
                } else {
                    local_port = std::stoi(value.substr(colon_pos1 + 1));
                }
                g_config.mappings.push_back({ public_port, local_port, timeout });
            }
        }
    }
    file.close();

    if (!g_config.auth_token.empty()) {
        g_config.use_token_auth = true;
    }
    return true;
}

// ============================ SSL ============================

void initSSL() {
    chirenat::openssl::init();
    LOG_INFO_FMT_M(MOD_CLIENT_SSL, "OpenSSL version: %s", OPENSSL_VERSION_TEXT);

    const SSL_METHOD* method = TLS_client_method();
    g_ssl_ctx = SSL_CTX_new(method);
    if (!g_ssl_ctx) {
        LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "Failed to create SSL context");
        ERR_print_errors_fp(stderr);
        exit(1);
    }

    SSL_CTX_set_options(g_ssl_ctx, SSL_OP_ALL | SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3);
    SSL_CTX_set_min_proto_version(g_ssl_ctx, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(g_ssl_ctx, TLS1_3_VERSION);
    SSL_CTX_set_mode(g_ssl_ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);

    if (g_config.verify_cert) {
        // P0: 证书固定 —— 用服务端证书自身作为信任锚（自签名部署可用）
        if (SSL_CTX_load_verify_locations(g_ssl_ctx, "certs/server.crt", nullptr) == 1) {
            SSL_CTX_set_verify(g_ssl_ctx, SSL_VERIFY_PEER, nullptr);
            LOG_INFO_M(MOD_CLIENT_SSL, "SSL certificate pinning enabled (certs/server.crt)");
        } else {
            LOG_WARN_M(MOD_CLIENT_SSL, "VERIFY_CERT=1 but certs/server.crt not loadable, verification disabled");
            SSL_CTX_set_verify(g_ssl_ctx, SSL_VERIFY_NONE, nullptr);
        }
    } else {
        SSL_CTX_set_verify(g_ssl_ctx, SSL_VERIFY_NONE, nullptr);
        LOG_WARN_M(MOD_CLIENT_SSL, "SSL certificate verification disabled (VERIFY_CERT=0), vulnerable to MITM");
    }
}

void cleanupSSL() {
    if (g_ssl) {
        SSL_shutdown(g_ssl);
        SSL_free(g_ssl);
        g_ssl = nullptr;
    }
    if (g_ssl_ctx) {
        SSL_CTX_free(g_ssl_ctx);
        g_ssl_ctx = nullptr;
    }
    chirenat::openssl::cleanup();
}

// 非阻塞 SSL 读：读尽本次可用数据。返回 false 表示 fatal
bool sslReadAll(Buffer& out) {
    char buf[65536];
    for (int i = 0; i < 16; i++) {   // 每次事件最多读 1MB
        int ret = SSL_read(g_ssl, buf, sizeof(buf));
        if (ret > 0) {
            out.append(buf, ret);
            continue;
        }
        int err = SSL_get_error(g_ssl, ret);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            return true;
        }
        if (err == SSL_ERROR_ZERO_RETURN) {
            LOG_ERROR_M(MOD_CLIENT_SSL, "Server disconnected (SSL close)");
            return false;
        }
        LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL read error: %d", err);
        return false;
    }
    return true;
}

// 非阻塞 SSL 写：直接从 Buffer 内存发送，无整缓冲拷贝
// 返回 1=全部发完  0=暂时阻塞  -1=致命错误
int flushBufferToSSL(Buffer& buf) {
    while (!buf.empty()) {
        size_t chunk = buf.size();
        if (chunk > 65536) chunk = 65536;
        int ret = SSL_write(g_ssl, buf.c_str(), (int)chunk);
        if (ret > 0) {
            buf.consume((size_t)ret);
            continue;
        }
        int err = SSL_get_error(g_ssl, ret);
        if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
            return 0;
        }
        LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL write error: %d", err);
        return -1;
    }
    return 1;
}

// 控制缓冲优先，再发数据缓冲；返回 1/0/-1
int flushOutgoing() {
    if (!g_ssl || !g_ssl_connected) return 1;
    int r = flushBufferToSSL(g_ctrl_buffer);
    if (r != 1) return r;
    return flushBufferToSSL(g_send_buffer);
}

// ============================ 隧道消息 ============================

// 控制消息入队（认证/心跳/ACK/CLOSE/PAUSE），优先于批量数据发送
bool sendMessage(uint16_t type, const std::string& payload) {
    uint16_t type_be = htons(type);
    uint32_t len_be = htonl((uint32_t)payload.size());
    g_ctrl_buffer.append((const char*)&type_be, 2);
    g_ctrl_buffer.append((const char*)&len_be, 4);
    g_ctrl_buffer.append(payload);
    return true;
}

// 数据消息入队（本地 -> 服务端批量数据）
bool sendData(uint32_t conn_id, const char* data, size_t len) {
    uint16_t type_be = htons((uint16_t)MSG_DATA);
    uint32_t len_be = htonl((uint32_t)(4 + len));
    uint32_t conn_id_be = htonl(conn_id);
    g_send_buffer.append((const char*)&type_be, 2);
    g_send_buffer.append((const char*)&len_be, 4);
    g_send_buffer.append((const char*)&conn_id_be, 4);
    g_send_buffer.append(data, len);
    return true;
}

bool sendConnControl(uint16_t type, uint32_t conn_id) {
    uint32_t conn_id_be = htonl(conn_id);
    return sendMessage(type, std::string((const char*)&conn_id_be, 4));
}

void sendConnectAck(uint32_t conn_id, bool success) {
    std::string payload;
    payload += (char)(success ? 1 : 0);
    uint32_t conn_id_be = htonl(conn_id);
    payload.append((const char*)&conn_id_be, 4);
    sendMessage(MSG_CONNECT_ACK, payload);
}

// ============================ 隧道连接管理 ============================

// 非阻塞连接服务端（P0: 阻塞 connect 最长可卡 20s+，期间心跳停发）
socket_t connectServerAsync() {
    socket_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == INVALID_SOCK) {
        LOG_ERROR_FMT_M(MOD_CLIENT_RECONNECT, "Failed to create socket, errno=%d", errno);
        return INVALID_SOCK;
    }

    uint32_t addr = 0;
    if (!resolveHost(g_config.server_ip, addr)) {
        LOG_ERROR_FMT_M(MOD_CLIENT_RECONNECT, "Cannot resolve server host: %s", g_config.server_ip.c_str());
        close_socket(sock);
        return INVALID_SOCK;
    }

    sockaddr_in srv_addr;
    memset(&srv_addr, 0, sizeof(srv_addr));
    srv_addr.sin_family = AF_INET;
    srv_addr.sin_port = htons((uint16_t)g_config.server_ctrl_port);
    srv_addr.sin_addr.s_addr = addr;

    setNonBlock(sock);
    int buf_size = 262144;
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, (const char*)&buf_size, sizeof(buf_size));
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char*)&buf_size, sizeof(buf_size));
    int tcp_nodelay = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char*)&tcp_nodelay, sizeof(tcp_nodelay));

    int ret = connect(sock, (sockaddr*)&srv_addr, sizeof(srv_addr));
    if (ret == SOCK_ERROR && !wouldBlock()) {
        LOG_ERROR_FMT_M(MOD_CLIENT_RECONNECT, "Connect to %s:%d failed immediately, errno=%d",
            g_config.server_ip.c_str(), g_config.server_ctrl_port, errno);
        close_socket(sock);
        return INVALID_SOCK;
    }

    LOG_INFO_FMT_M(MOD_CLIENT_RECONNECT, "Connecting to server: %s:%d, FD=%d",
        g_config.server_ip.c_str(), g_config.server_ctrl_port, (int)sock);
    return sock;
}

// SSL 握手单步推进。返回 1=完成 0=进行中 -1=失败
int doSSLConnectStep() {
    int ret = SSL_connect(g_ssl);
    if (ret == 1) {
        g_ssl_connected = true;
        LOG_INFO_M(MOD_CLIENT_SSL, "SSL handshake completed");
        return 1;
    }
    int err = SSL_get_error(g_ssl, ret);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
        return 0;
    }
    LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL handshake failed: error=%d", err);
    return -1;
}

void closeLocalConnNow(LocalConnection* lc) {
    if (lc->fd != INVALID_SOCK) close_socket(lc->fd);
    delete lc;
}

void closeTunnel() {
    LOG_INFO_FMT_M(MOD_CLIENT_RECONNECT, "Closing tunnel, local connections dropped: %d", (int)g_local_conns.size());
    if (g_ssl) {
        SSL_shutdown(g_ssl);
        SSL_free(g_ssl);
        g_ssl = nullptr;
    }
    if (g_tunnel_fd != INVALID_SOCK) {
        close_socket(g_tunnel_fd);
        g_tunnel_fd = INVALID_SOCK;
    }
    g_tcp_connected = false;
    g_ssl_connected = false;
    g_authenticated = false;
    g_auth_sent_time = 0;
    g_upload_paused = false;
    g_need_heartbeat.store(false);
    g_ctrl_buffer.clear();
    g_send_buffer.clear();
    g_recv_buffer.clear();

    // 单线程数据面：无并发引用，可立即安全清理全部本地连接
    for (auto& pair : g_local_conns) {
        closeLocalConnNow(pair.second);
    }
    g_local_conns.clear();
}

void heartbeatWorker() {
    while (g_running.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(g_config.heartbeat_interval));
        if (g_authenticated) {
            g_need_heartbeat.store(true);
        }
    }
}

// ============================ 服务端消息处理 ============================

void handleAuthAck(const std::string& payload) {
    if (payload.size() >= 1 && payload[0] == 1) {
        g_authenticated = true;
        g_auth_sent_time = 0;
        LOG_INFO_FMT_M(MOD_CLIENT_AUTH, "%s authentication successful",
            g_config.use_token_auth ? "Token" : "Password");
    } else {
        LOG_ERROR_M(MOD_CLIENT_AUTH, "Authentication failed!");
        g_authenticated = false;
        // 认证失败由主循环关闭隧道重连
    }
}

void handleMappingConfig(const std::string& payload) {
    if (payload.size() < 2) return;

    const char* data = payload.c_str();
    uint16_t count = ntohs(*(uint16_t*)data);
    data += 2;

    LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "Received %d port mappings from server", count);

    std::map<int, ServerMapping> new_mappings;
    for (uint16_t i = 0; i < count; i++) {
        if ((size_t)(data - payload.c_str()) + 9 > payload.size()) break;

        ServerMapping m;
        m.mapping_id = ntohl(*(uint32_t*)data);
        data += 4;
        m.tunnel_port = ntohs(*(uint16_t*)data);
        data += 2;
        m.local_port = ntohs(*(uint16_t*)data);
        data += 2;

        uint8_t protocol_type = *(uint8_t*)data;
        data += 1;
        if (protocol_type == 1) m.protocol = "http";
        else if (protocol_type == 2) m.protocol = "https";
        else m.protocol = "tcp";

        uint8_t host_len = *(uint8_t*)data;
        data += 1;
        if (host_len > 0 && (size_t)(data - payload.c_str() + host_len) <= payload.size()) {
            m.local_host = std::string(data, host_len);
            data += host_len;
        } else {
            m.local_host = "127.0.0.1";
        }

        new_mappings[m.tunnel_port] = m;
        LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "  Mapping: tunnel_port=%d -> %s:%d (protocol=%s)",
            m.tunnel_port, m.local_host.c_str(), m.local_port, m.protocol.c_str());
    }

    g_server_mappings = new_mappings;
    LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "Port mappings updated: %d entries", (int)g_server_mappings.size());
}

// P0/P1: 本地连接改为非阻塞异步建立，不再阻塞网络线程
void handleConnect(const std::string& payload) {
    if (payload.size() < 6) return;

    uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
    uint16_t public_port = ntohs(*(uint16_t*)(payload.c_str() + 4));

    int local_port = -1;
    std::string local_host = "127.0.0.1";

    // 域名路由扩展：检查是否携带 backend_ip:port（flags=1 时有扩展字段）
    bool has_backend = (payload.size() > 6 && (uint8_t)payload[6] == 1);
    if (has_backend && payload.size() >= 9) {
        uint8_t ip_len = (uint8_t)payload[7];
        if (payload.size() >= (size_t)(8 + ip_len + 2)) {
            local_host = payload.substr(8, ip_len);
            uint16_t bp = ntohs(*(uint16_t*)(payload.c_str() + 8 + ip_len));
            local_port = bp;
            LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "Domain route backend: %s:%d (conn_id=%u)",
                local_host.c_str(), local_port, conn_id);
        }
    }

    if (local_port == -1) {
        auto it = g_server_mappings.find(public_port);
        if (it != g_server_mappings.end()) {
            local_port = it->second.local_port;
            local_host = it->second.local_host;
        }
        if (local_port == -1) {
            for (const auto& m : g_config.mappings) {
                if (m.public_port == (int)public_port) {
                    local_port = m.local_port;
                    break;
                }
            }
        }
    }

    if (local_port == -1) {
        LOG_ERROR_FMT_M(MOD_CLIENT_LOCALPORT, "No mapping for public_port=%d, conn_id=%u", public_port, conn_id);
        sendConnectAck(conn_id, false);
        sendConnControl(MSG_CLOSE, conn_id);
        return;
    }

    uint32_t addr = 0;
    if (!resolveHost(local_host, addr)) {
        LOG_ERROR_FMT_M(MOD_CLIENT_LOCALPORT, "Cannot resolve local host %s:%d (conn_id=%u)",
            local_host.c_str(), local_port, conn_id);
        sendConnectAck(conn_id, false);
        sendConnControl(MSG_CLOSE, conn_id);
        return;
    }

    socket_t local_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (local_fd == INVALID_SOCK) {
        LOG_ERROR_FMT_M(MOD_CLIENT_LOCALPORT, "socket() failed for local connect, errno=%d", errno);
        sendConnectAck(conn_id, false);
        sendConnControl(MSG_CLOSE, conn_id);
        return;
    }

    sockaddr_in addr_in;
    memset(&addr_in, 0, sizeof(addr_in));
    addr_in.sin_family = AF_INET;
    addr_in.sin_addr.s_addr = addr;
    addr_in.sin_port = htons((uint16_t)local_port);

    setNonBlock(local_fd);
    int nodelay = 1;
    setsockopt(local_fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));

    int ret = connect(local_fd, (sockaddr*)&addr_in, sizeof(addr_in));
    if (ret == SOCK_ERROR && !wouldBlock()) {
        LOG_ERROR_FMT_M(MOD_CLIENT_LOCALPORT, "Local connect failed immediately: %s:%d (errno=%d)",
            local_host.c_str(), local_port, errno);
        close_socket(local_fd);
        sendConnectAck(conn_id, false);
        sendConnControl(MSG_CLOSE, conn_id);
        return;
    }

    LocalConnection* lc = new LocalConnection();
    lc->fd = local_fd;
    lc->conn_id = (int)conn_id;
    lc->public_port = public_port;
    lc->local_port = local_port;
    lc->local_host = local_host;
    lc->state = LocalConnection::CONNECTING;
    lc->connect_start = getTimestampMs();
    lc->last_active = getTimestamp();
    g_local_conns[(int)conn_id] = lc;

    LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "Connecting to local service (async): %s:%d (conn_id=%u, public %d)",
        local_host.c_str(), local_port, conn_id, public_port);
}

void handleData(const std::string& payload) {
    if (payload.size() < 4) return;

    uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
    size_t data_len = payload.size() - 4;

    auto it = g_local_conns.find((int)conn_id);
    if (it == g_local_conns.end()) {
        LOG_WARN_FMT_M(MOD_CLIENT_LOCALPORT, "Data for unknown conn_id=%u (%zu bytes dropped)", conn_id, data_len);
        return;
    }
    LocalConnection* lc = it->second;
    if (lc->needs_close) return;

    // 单次消息上限内（MAX_MESSAGE_LEN），lc->send_buffer 由 MSG_PAUSE 背压链约束
    lc->send_buffer.append(payload.data() + 4, data_len);
    lc->last_active = getTimestamp();
    g_stats_down += data_len;
}

void processServerData() {
    while (g_running.load() && g_recv_buffer.size() >= MSG_HEADER_SIZE) {
        uint16_t type = ntohs(*(uint16_t*)g_recv_buffer.c_str());
        uint32_t len = ntohl(*(uint32_t*)(g_recv_buffer.c_str() + 2));

        // P0: 消息超限 -> 断开重连（原实现直接退出进程，且 BUF_SIZE=1MB 时会误判自杀）
        if (len > MAX_MESSAGE_LEN) {
            LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "Invalid message length: %u bytes (max %d), reconnecting",
                len, MAX_MESSAGE_LEN);
            closeTunnel();
            return;
        }

        if (g_recv_buffer.size() < MSG_HEADER_SIZE + len) break;

        std::string payload = g_recv_buffer.substr(MSG_HEADER_SIZE, len);
        g_recv_buffer.consume(MSG_HEADER_SIZE + len);

        switch (type) {
            case MSG_AUTH_ACK:
                handleAuthAck(payload);
                break;
            case MSG_HEARTBEAT_ACK:
                LOG_DEBUG_M(MOD_CLIENT_HEARTBEAT, "Heartbeat acknowledged");
                break;
            case MSG_CONNECT:
                handleConnect(payload);
                break;
            case MSG_CONNECT_ACK:
                if (payload.size() >= 5) {
                    uint32_t ack_conn_id = ntohl(*(uint32_t*)(payload.c_str() + 1));
                    bool ack_success = (payload[0] == 1);
                    if (ack_success) {
                        LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "Connect ack: conn_id=%u, success=true", ack_conn_id);
                    } else {
                        LOG_WARN_FMT_M(MOD_CLIENT_LOCALPORT,
                            "Connect ack: conn_id=%u, success=false (server rejected, may be quota limit or local service unavailable)",
                            ack_conn_id);
                        auto ack_it = g_local_conns.find((int)ack_conn_id);
                        if (ack_it != g_local_conns.end()) {
                            ack_it->second->needs_close = true;
                        }
                    }
                }
                break;
            case MSG_DATA:
                handleData(payload);
                break;
            case MSG_CLOSE:
                if (payload.size() >= 4) {
                    uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
                    auto it = g_local_conns.find((int)conn_id);
                    if (it != g_local_conns.end()) {
                        it->second->needs_close = true;
                    }
                }
                break;
            case MSG_MAPPING_CONFIG:
                handleMappingConfig(payload);
                break;
            // P1 背压：用户消费慢 -> 暂停读取对应本地连接
            case MSG_PAUSE:
                if (payload.size() >= 4) {
                    uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
                    auto it = g_local_conns.find((int)conn_id);
                    if (it != g_local_conns.end()) {
                        it->second->downstream_paused = true;
                        LOG_DEBUG_FMT_M(MOD_CLIENT_LOCALPORT, "Downstream paused by server: conn_id=%u", conn_id);
                    }
                }
                break;
            case MSG_RESUME:
                if (payload.size() >= 4) {
                    uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
                    auto it = g_local_conns.find((int)conn_id);
                    if (it != g_local_conns.end()) {
                        it->second->downstream_paused = false;
                        LOG_DEBUG_FMT_M(MOD_CLIENT_LOCALPORT, "Downstream resumed by server: conn_id=%u", conn_id);
                    }
                }
                break;
            default:
                LOG_WARN_FMT_M(MOD_CLIENT_SSL, "Unknown message type: %d", type);
                break;
        }
    }
}

// ============================ 本地连接事件 ============================

// CONNECTING 完成/失败处理
void finishLocalConnect(LocalConnection* lc, bool success) {
    if (success) {
        lc->state = LocalConnection::CONNECTED;
        lc->last_active = getTimestamp();
        sendConnectAck((uint32_t)lc->conn_id, true);
        LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "Connected to local service: %s:%d (conn_id=%d, public %d)",
            lc->local_host.c_str(), lc->local_port, lc->conn_id, lc->public_port);
    } else {
        LOG_ERROR_FMT_M(MOD_CLIENT_LOCALPORT, "Local connect failed: %s:%d (conn_id=%d)",
            lc->local_host.c_str(), lc->local_port, lc->conn_id);
        sendConnectAck((uint32_t)lc->conn_id, false);
        sendConnControl(MSG_CLOSE, (uint32_t)lc->conn_id);
        g_local_conns.erase(lc->conn_id);
        closeLocalConnNow(lc);
    }
}

void logStats() {
    static uint64_t last_up = 0;
    static uint64_t last_down = 0;
    static uint64_t last_time = 0;
    uint64_t now = getTimestamp();
    if (last_time == 0) {
        last_time = now;
        return;
    }
    uint64_t dt = now - last_time;
    if (dt == 0) return;
    LOG_INFO_FMT_M(MOD_CLIENT_MAIN,
        "[Stats] conns=%d tunnel=%s up=%.1f KB/s down=%.1f KB/s total(up=%.1f MB, down=%.1f MB)",
        (int)g_local_conns.size(), g_authenticated ? "up" : "down",
        (g_stats_up - last_up) / 1024.0 / (double)dt,
        (g_stats_down - last_down) / 1024.0 / (double)dt,
        g_stats_up / 1024.0 / 1024.0, g_stats_down / 1024.0 / 1024.0);
    last_up = g_stats_up;
    last_down = g_stats_down;
    last_time = now;
}

// ============================ 网络主循环（单线程数据面） ============================

void networkLoop() {
    uint64_t last_stats = getTimestampMs();

    while (g_running.load()) {
        // ---- 连接阶段 ----
        if (g_tunnel_fd == INVALID_SOCK) {
            if (g_ssl) {
                SSL_free(g_ssl);
                g_ssl = nullptr;
            }
            g_tcp_connected = false;
            g_ssl_connected = false;
            g_authenticated = false;
            g_upload_paused = false;
            g_ctrl_buffer.clear();
            g_send_buffer.clear();
            g_recv_buffer.clear();

            g_tunnel_fd = connectServerAsync();
            if (g_tunnel_fd == INVALID_SOCK) {
                LOG_WARN_FMT_M(MOD_CLIENT_RECONNECT, "Connection failed, retrying in %ds...", g_config.reconnect_interval);
                for (int i = 0; i < g_config.reconnect_interval * 10 && g_running.load(); i++) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                continue;
            }
            g_ssl = SSL_new(g_ssl_ctx);
            SSL_set_fd(g_ssl, (int)g_tunnel_fd);
            g_tcp_connect_start = getTimestampMs();
            g_ssl_connect_start = getTimestampMs();
            continue;
        }

        uint64_t now_ms = getTimestampMs();

        // ---- 超时检查 ----
        if (!g_tcp_connected && now_ms - g_tcp_connect_start > (uint64_t)TCP_CONNECT_TIMEOUT * 1000) {
            LOG_ERROR_M(MOD_CLIENT_RECONNECT, "TCP connect timeout, reconnecting...");
            closeTunnel();
            continue;
        }
        if (g_tcp_connected && !g_ssl_connected && now_ms - g_ssl_connect_start > (uint64_t)SSL_HANDSHAKE_TIMEOUT * 1000) {
            LOG_ERROR_M(MOD_CLIENT_SSL, "SSL handshake timeout, reconnecting...");
            closeTunnel();
            continue;
        }
        if (g_ssl_connected && !g_authenticated && g_auth_sent_time > 0 &&
            now_ms - g_auth_sent_time > (uint64_t)AUTH_TIMEOUT * 1000) {
            LOG_ERROR_M(MOD_CLIENT_AUTH, "Authentication timeout, reconnecting...");
            closeTunnel();
            continue;
        }

        // ---- 构建 fd 集合 ----
        fd_set read_fds;
        fd_set write_fds;
        FD_ZERO(&read_fds);
        FD_ZERO(&write_fds);

        // 隧道：TCP 已连后始终关注读；写关注 = 连接中/握手中/有待发数据
        FD_SET(g_tunnel_fd, &read_fds);
        bool tunnel_need_write = !g_tcp_connected || !g_ssl_connected ||
                                 g_need_heartbeat.load() ||
                                 !g_ctrl_buffer.empty() || !g_send_buffer.empty();
        if (tunnel_need_write) {
            FD_SET(g_tunnel_fd, &write_fds);
        }
        socket_t max_fd = g_tunnel_fd;

        for (const auto& pair : g_local_conns) {
            LocalConnection* lc = pair.second;
            if (lc->state == LocalConnection::CONNECTING) {
                FD_SET(lc->fd, &write_fds);
            } else {
                // P1 背压：全局上行暂停或对端暂停时停读本地连接
                if (!lc->needs_close && !lc->downstream_paused && !g_upload_paused) {
                    FD_SET(lc->fd, &read_fds);
                }
                if (!lc->send_buffer.empty()) {
                    FD_SET(lc->fd, &write_fds);
                }
            }
            if (lc->fd > max_fd) max_fd = lc->fd;
        }

        struct timeval timeout;
        timeout.tv_sec = 1;
        timeout.tv_usec = 0;   // 事件驱动：有事件立即返回，空闲 1s 醒来检查超时/统计

        int ret = select((int)max_fd + 1, &read_fds, &write_fds, nullptr, &timeout);
        if (ret < 0) {
#ifdef _WIN32
            int err = WSAGetLastError();
            if (err == WSAEINTR) continue;
#else
            if (errno == EINTR) continue;
#endif
            LOG_ERROR_FMT_M(MOD_CLIENT_MAIN, "Select error (errno=%d), reconnecting", errno);
            closeTunnel();
            continue;
        }
        if (ret == 0) {
            // 超时：仅做统计
            if (now_ms - last_stats >= 60000) {
                logStats();
                last_stats = now_ms;
            }
            continue;
        }

        // ---- 隧道可写：TCP 连接完成 / SSL 握手 / 刷缓冲 ----
        if (FD_ISSET(g_tunnel_fd, &write_fds)) {
            if (!g_tcp_connected) {
                int so_err = 0;
                socklen_t optlen = sizeof(so_err);
                if (getsockopt(g_tunnel_fd, SOL_SOCKET, SO_ERROR, (char*)&so_err, &optlen) != 0 || so_err != 0) {
                    LOG_ERROR_FMT_M(MOD_CLIENT_RECONNECT, "TCP connect failed: %s:%d, errno=%d",
                        g_config.server_ip.c_str(), g_config.server_ctrl_port, so_err);
                    closeTunnel();
                    continue;
                }
                g_tcp_connected = true;
                g_ssl_connect_start = getTimestampMs();
                LOG_INFO_M(MOD_CLIENT_RECONNECT, "TCP connected to server");
            } else if (!g_ssl_connected) {
                int ssl_ret = doSSLConnectStep();
                if (ssl_ret == -1) {
                    closeTunnel();
                    continue;
                }
                if (ssl_ret == 1) {
                    // 发送认证（控制缓冲优先）
                    if (g_config.use_token_auth && !g_config.auth_token.empty()) {
                        sendMessage(MSG_AUTH, g_config.auth_token);
                    } else {
                        sendMessage(MSG_AUTH, g_config.password);
                    }
                    g_auth_sent_time = getTimestampMs();
                    LOG_INFO_M(MOD_CLIENT_AUTH, "Authentication sent to server");
                    if (flushOutgoing() < 0) {
                        closeTunnel();
                        continue;
                    }
                }
            } else {
                int fr = flushOutgoing();
                if (fr < 0) {
                    closeTunnel();
                    continue;
                }
                // P1 背压恢复：上行缓冲降到低水位以下
                if (g_upload_paused && g_ctrl_buffer.size() + g_send_buffer.size() < g_config.send_watermark / 2) {
                    g_upload_paused = false;
                    LOG_INFO_M(MOD_CLIENT_LOCALPORT, "Upload buffer drained, resuming local reads");
                }
                if (g_need_heartbeat.exchange(false)) {
                    sendMessage(MSG_HEARTBEAT, "");
                    if (flushOutgoing() < 0) {
                        closeTunnel();
                        continue;
                    }
                }
            }
        }

        if (!g_running.load()) break;

        // ---- 隧道可读：SSL 握手推进 / 读服务端消息 ----
        if (FD_ISSET(g_tunnel_fd, &read_fds) && g_tcp_connected) {
            if (!g_ssl_connected) {
                int ssl_ret = doSSLConnectStep();
                if (ssl_ret == -1) {
                    closeTunnel();
                    continue;
                }
                if (ssl_ret == 1) {
                    if (g_config.use_token_auth && !g_config.auth_token.empty()) {
                        sendMessage(MSG_AUTH, g_config.auth_token);
                    } else {
                        sendMessage(MSG_AUTH, g_config.password);
                    }
                    g_auth_sent_time = getTimestampMs();
                    LOG_INFO_M(MOD_CLIENT_AUTH, "Authentication sent to server");
                    if (flushOutgoing() < 0) {
                        closeTunnel();
                        continue;
                    }
                }
            } else {
                if (!sslReadAll(g_recv_buffer)) {
                    closeTunnel();
                    continue;
                }
                processServerData();
                if (!g_running.load() || g_tunnel_fd == INVALID_SOCK) {
                    continue;   // processServerData 内部可能触发重连
                }
            }
        }

        if (!g_running.load()) break;

        // ---- 本地连接处理 ----
        for (auto it = g_local_conns.begin(); it != g_local_conns.end();) {
            LocalConnection* lc = it->second;
            ++it;   // 先推进迭代器，处理中可能删除当前元素

            if (lc->state == LocalConnection::CONNECTING) {
                // 连接超时
                if (getTimestampMs() - lc->connect_start > (uint64_t)g_config.connect_timeout * 1000) {
                    LOG_ERROR_FMT_M(MOD_CLIENT_LOCALPORT, "Local connect timeout: %s:%d (conn_id=%d)",
                        lc->local_host.c_str(), lc->local_port, lc->conn_id);
                    sendConnectAck((uint32_t)lc->conn_id, false);
                    sendConnControl(MSG_CLOSE, (uint32_t)lc->conn_id);
                    g_local_conns.erase(lc->conn_id);
                    closeLocalConnNow(lc);
                    continue;
                }
                // 连接完成
                if (FD_ISSET(lc->fd, &write_fds)) {
                    int so_err = 0;
                    socklen_t optlen = sizeof(so_err);
                    if (getsockopt(lc->fd, SOL_SOCKET, SO_ERROR, (char*)&so_err, &optlen) != 0 || so_err != 0) {
                        finishLocalConnect(lc, false);
                    } else {
                        finishLocalConnect(lc, true);
                    }
                }
                continue;
            }

            // 已连接：排空检查
            if (lc->needs_close && lc->send_buffer.empty()) {
                if (g_authenticated) {
                    sendConnControl(MSG_CLOSE, (uint32_t)lc->conn_id);
                }
                g_local_conns.erase(lc->conn_id);
                closeLocalConnNow(lc);
                continue;
            }

            // 可写：向本地服务发送数据
            if (FD_ISSET(lc->fd, &write_fds) && !lc->send_buffer.empty()) {
                bool send_error = false;
                while (!lc->send_buffer.empty()) {
                    size_t chunk = lc->send_buffer.size();
                    if (chunk > 65536) chunk = 65536;
                    int sn = send(lc->fd, lc->send_buffer.c_str(), (int)chunk, 0);
                    if (sn > 0) {
                        lc->send_buffer.consume((size_t)sn);
                        lc->last_active = getTimestamp();
                        continue;
                    }
                    if (sn == 0 || !wouldBlock()) {
                        send_error = true;
                    }
                    break;   // EAGAIN
                }

                if (send_error) {
                    lc->needs_close = true;
                } else {
                    // P1 背压恢复：本地服务消费追上 -> 通知服务端恢复读取 user fd
                    if (lc->sent_up_pause && lc->send_buffer.size() < g_config.send_watermark / 4) {
                        lc->sent_up_pause = false;
                        if (g_authenticated) {
                            sendConnControl(MSG_RESUME, (uint32_t)lc->conn_id);
                            LOG_DEBUG_FMT_M(MOD_CLIENT_LOCALPORT, "Upstream RESUME sent: conn_id=%d", lc->conn_id);
                        }
                    }
                }
            }

            if (lc->needs_close) {
                if (lc->send_buffer.empty()) {
                    if (g_authenticated) {
                        sendConnControl(MSG_CLOSE, (uint32_t)lc->conn_id);
                    }
                    g_local_conns.erase(lc->conn_id);
                    closeLocalConnNow(lc);
                }
                continue;
            }

            // 可读：从本地服务读取 -> 上行发送
            if (FD_ISSET(lc->fd, &read_fds) && !lc->downstream_paused && !g_upload_paused) {
                char buf[65536];
                size_t pass_cap = (size_t)g_config.buf_size;
                std::string stage;
                stage.reserve(pass_cap < 65536 ? 65536 : pass_cap);
                size_t total = 0;
                bool peer_closed = false;

                while (total < pass_cap) {
                    size_t want = pass_cap - total;
                    if (want > sizeof(buf)) want = sizeof(buf);
                    int rn = recv(lc->fd, buf, (int)want, 0);
                    if (rn > 0) {
                        stage.append(buf, (size_t)rn);
                        total += (size_t)rn;
                        continue;
                    }
                    if (rn == 0 || !wouldBlock()) {
                        peer_closed = true;
                    }
                    break;
                }

                if (total > 0) {
                    lc->last_active = getTimestamp();
                    g_stats_up += total;
                    sendData((uint32_t)lc->conn_id, stage.data(), total);

                    // 立即尝试发送（控制缓冲优先，小消息零延迟）
                    int fr = flushOutgoing();
                    if (fr < 0) {
                        // SSL fatal：交给下一轮隧道处理（g_ssl_connected 已无意义，直接重建）
                        closeTunnel();
                        break;
                    }
                    // P1 背压：上行缓冲高水位 -> 暂停读取全部本地连接
                    if (!g_upload_paused && g_send_buffer.size() >= g_config.send_watermark) {
                        g_upload_paused = true;
                        LOG_WARN_FMT_M(MOD_CLIENT_LOCALPORT,
                            "Upload buffer high water (%zu), pausing local reads", g_send_buffer.size());
                    }
                    // P1 背压：本地服务消费慢 -> 请求服务端暂停读 user fd
                    if (!lc->sent_up_pause && lc->send_buffer.size() >= g_config.send_watermark / 2) {
                        lc->sent_up_pause = true;
                        if (g_authenticated) {
                            sendConnControl(MSG_PAUSE, (uint32_t)lc->conn_id);
                            LOG_WARN_FMT_M(MOD_CLIENT_LOCALPORT,
                                "Backpressure PAUSE sent: conn_id=%d, buffered=%zu",
                                lc->conn_id, lc->send_buffer.size());
                        }
                    }
                }

                if (peer_closed) {
                    lc->needs_close = true;
                    if (lc->send_buffer.empty()) {
                        if (g_authenticated) {
                            sendConnControl(MSG_CLOSE, (uint32_t)lc->conn_id);
                        }
                        g_local_conns.erase(lc->conn_id);
                        closeLocalConnNow(lc);
                    }
                }
            }
        }

        if (getTimestampMs() - last_stats >= 60000) {
            logStats();
            last_stats = getTimestampMs();
        }
    }
}

// ============================ 信号处理 ============================

void signalHandler(int sig) {
    g_running.store(false);
#ifdef _WIN32
    if (g_tray_icon) {
        PostQuitMessage(0);
    }
#else
    (void)sig;
#endif
    LOG_INFO_FMT_M(MOD_CLIENT_MAIN, "Received signal %d, shutting down...", sig);
}

// ============================ 主函数 ============================

int main(int argc, char* argv[]) {
    std::string config_file = "config.ini";
    if (argc > 1) {
        config_file = argv[1];
    }
    loadConfig(config_file);

    g_logger = new Logger("Client");
    g_logger->init(g_config.log_config);

    LOG_INFO_M(MOD_CLIENT_MAIN, "ChireNat Client starting...");
    LOG_INFO_FMT_M(MOD_CLIENT_MAIN,
        "Config: server=%s:%d, watermark=%zuMB, buf_size=%d, connect_timeout=%ds",
        g_config.server_ip.c_str(), g_config.server_ctrl_port,
        g_config.send_watermark / (1024 * 1024), g_config.buf_size, g_config.connect_timeout);

#ifdef _WIN32
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        LOG_ERROR_FMT_M(MOD_CLIENT_MAIN, "WSAStartup failed, error=%d", WSAGetLastError());
        return 1;
    }
    LOG_INFO_M(MOD_CLIENT_MAIN, "Winsock initialized successfully");
#else
    std::signal(SIGINT, signalHandler);
    std::signal(SIGTERM, signalHandler);
#endif

    LOG_INFO_M(MOD_CLIENT_SSL, "Initializing SSL context...");
    initSSL();

    std::thread heartbeat_thread(heartbeatWorker);
    LOG_INFO_FMT_M(MOD_CLIENT_HEARTBEAT, "Heartbeat worker started, interval=%ds", g_config.heartbeat_interval);

    LOG_INFO_FMT_M(MOD_CLIENT_MAIN, "ChireNat Client started, connecting to %s:%d",
        g_config.server_ip.c_str(), g_config.server_ctrl_port);

#ifdef _WIN32
    g_tray_icon = new TrayIcon();
    std::string icon_path = "../../assets/logo.png";
    if (g_tray_icon->init(icon_path)) {
        LOG_INFO_M(MOD_CLIENT_MAIN, "System tray icon initialized");
    } else {
        LOG_WARN_M(MOD_CLIENT_MAIN, "Failed to initialize system tray icon, using default");
    }

    std::thread network_thread([]() {
        networkLoop();
    });
    g_tray_icon->runMessageLoop();
    network_thread.join();
#else
    networkLoop();
    heartbeat_thread.join();
#endif

    // 清理
    for (auto& pair : g_local_conns) {
        closeLocalConnNow(pair.second);
    }
    g_local_conns.clear();

    if (g_tunnel_fd != INVALID_SOCK) {
        close_socket(g_tunnel_fd);
        g_tunnel_fd = INVALID_SOCK;
    }
    if (g_ssl) {
        SSL_free(g_ssl);
        g_ssl = nullptr;
    }

    heartbeat_thread.detach();

    cleanupSSL();

#ifdef _WIN32
    WSACleanup();
    if (g_tray_icon) {
        g_tray_icon->cleanup();
        delete g_tray_icon;
        g_tray_icon = nullptr;
    }
#endif

    if (g_logger) {
        g_logger->info(MOD_CLIENT_MAIN, "Shutdown completed");
        g_logger->close();
        delete g_logger;
        g_logger = nullptr;
    }
    return 0;
}
