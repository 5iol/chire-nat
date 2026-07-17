#include <iostream>
#include <cstring>
#include <string>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <vector>
#include <map>
#include <mutex>
#include <thread>
#include <chrono>
#include <atomic>

#include <chirenat/thread_pool.h>
#include <chirenat/logger.h>

#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #pragma comment(lib, "ws2_32.lib")
    typedef SOCKET socket_t;
    #define INVALID_SOCK INVALID_SOCKET
    #define SOCK_ERROR SOCKET_ERROR
    #define close_socket(s) closesocket(s)
    #define sleep_sec(s) Sleep((s)*1000)
    typedef int socklen_t;
    typedef int ssize_t;
#else
    #include <unistd.h>
    #include <fcntl.h>
    #include <signal.h>
    #include <sys/socket.h>
    #include <sys/select.h>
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

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/crypto.h>

#define HEARTBEAT_INTERVAL 3
#define RECONNECT_INTERVAL 3
#define DEFAULT_TIMEOUT 60
#define MAX_WORKER_THREADS 20
#define DEFAULT_WORKER_THREADS 4
#define DEFAULT_BUF_SIZE 65536
#define MAX_BUF_SIZE 1048576
#define MIN_BUF_SIZE 4096

enum MessageType {
    MSG_AUTH = 0x01,
    MSG_AUTH_ACK = 0x02,
    MSG_HEARTBEAT = 0x03,
    MSG_HEARTBEAT_ACK = 0x04,
    MSG_CONNECT = 0x05,
    MSG_CONNECT_ACK = 0x06,
    MSG_DATA = 0x07,
    MSG_CLOSE = 0x08
};

struct PortMapping {
    int public_port;
    int local_port;
    int timeout;
};

struct ClientConfig {
    std::string server_ip;
    int server_ctrl_port;
    std::string password;
    std::vector<PortMapping> mappings;
    int heartbeat_interval;
    int reconnect_interval;
    bool verify_cert;
    int worker_threads;
    int buf_size;
    LogConfig log_config;
};

struct Buffer {
    std::string data;
    size_t read_pos;
    
    Buffer() : read_pos(0) {}
    
    size_t size() const { return data.size() - read_pos; }
    bool empty() const { return read_pos >= data.size(); }
    
    const char* c_str() const { return data.c_str() + read_pos; }
    
    void append(const char* src, size_t len) {
        data.append(src, len);
    }
    
    void append(const std::string& str) {
        data.append(str);
    }
    
    void consume(size_t len) {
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
        return data.substr(read_pos + pos, len);
    }
};

struct LocalConnection {
    socket_t fd;
    int conn_id;
    int public_port;
    int local_port;
    Buffer send_buffer;
    Buffer recv_buffer;
    uint64_t last_active;
    std::atomic<bool> busy;
    std::atomic<bool> needs_close;
};

ClientConfig g_config;
socket_t g_tunnel_fd = INVALID_SOCK;
SSL* g_ssl = nullptr;
SSL_CTX* g_ssl_ctx = nullptr;
std::map<int, LocalConnection*> g_local_conns;
std::mutex g_mutex;
std::mutex g_ssl_mutex;
bool g_running = true;
bool g_authenticated = false;
bool g_ssl_connected = false;
bool g_need_heartbeat = false;
Buffer g_send_buffer;
Buffer g_recv_buffer;
uint64_t g_ssl_connect_start = 0;
ThreadPool* g_thread_pool = nullptr;
Logger* g_logger = nullptr;
std::atomic<bool> g_log_enabled(false);
std::atomic<int> g_log_level(1);
socket_t g_max_local_fd = INVALID_SOCK;
std::atomic<bool> g_has_pending_write(false);
TrayIcon* g_tray_icon = nullptr;

uint64_t getTimestamp() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
}

void trim(std::string &s) {
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [](int ch) {
        return !std::isspace(ch);
    }));
    s.erase(std::find_if(s.rbegin(), s.rend(), [](int ch) {
        return !std::isspace(ch);
    }).base(), s.end());
}

bool loadConfig(const std::string &filename) {
    std::ifstream file(filename);
    if (!file.is_open()) {
        LOG_WARN_FMT_M(MOD_CLIENT_MAIN, "Config file not found: %s, using defaults", filename.c_str());
        g_config.server_ip = "127.0.0.1";
    g_config.server_ctrl_port = 9000;
    g_config.password = "chirenat_pass";
    g_config.mappings.push_back({80, 8080, 60});
    g_config.mappings.push_back({443, 8443, 60});
    g_config.mappings.push_back({3306, 3306, 300});
    g_config.mappings.push_back({2222, 22, 300});
    g_config.mappings.push_back({8080, 8080, 60});
    g_config.mappings.push_back({9418, 9418, 300});
    g_config.heartbeat_interval = HEARTBEAT_INTERVAL;
    g_config.reconnect_interval = RECONNECT_INTERVAL;
    g_config.verify_cert = false;
    g_config.worker_threads = DEFAULT_WORKER_THREADS;
    g_config.buf_size = DEFAULT_BUF_SIZE;
    g_config.log_config.log_enable = true;
    g_config.log_config.log_level = LogLevel::INFO;
    g_config.log_config.log_path = "./log/";
    return false;
    }

    g_config.server_ip = "127.0.0.1";
    g_config.server_ctrl_port = 9000;
    g_config.password = "chirenat_pass";
    g_config.heartbeat_interval = HEARTBEAT_INTERVAL;
    g_config.reconnect_interval = RECONNECT_INTERVAL;
    g_config.verify_cert = false;
    g_config.worker_threads = DEFAULT_WORKER_THREADS;
    g_config.buf_size = DEFAULT_BUF_SIZE;
    g_config.log_config.log_enable = true;
    g_config.log_config.log_level = LogLevel::INFO;
    g_config.log_config.log_path = "./log/";

    std::string line;
    while (std::getline(file, line)) {
        trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;

        size_t eq_pos = line.find('=');
        if (eq_pos == std::string::npos) continue;

        std::string key = line.substr(0, eq_pos);
        std::string value = line.substr(eq_pos + 1);
        trim(key);
        trim(value);

        if (key == "SERVER_IP") {
            g_config.server_ip = value;
        } else if (key == "SERVER_CTRL_PORT") {
            g_config.server_ctrl_port = std::stoi(value);
        } else if (key == "PASSWORD") {
            g_config.password = value;
        } else if (key == "HEARTBEAT_INTERVAL") {
            g_config.heartbeat_interval = std::stoi(value);
        } else if (key == "RECONNECT_INTERVAL") {
            g_config.reconnect_interval = std::stoi(value);
        } else if (key == "VERIFY_CERT") {
            g_config.verify_cert = (value == "true" || value == "1");
        } else if (key == "WORKER_THREADS") {
            int threads = std::stoi(value);
            if (threads > 0 && threads <= MAX_WORKER_THREADS) {
                g_config.worker_threads = threads;
            } else if (threads > MAX_WORKER_THREADS) {
                g_config.worker_threads = MAX_WORKER_THREADS;
                LOG_WARN_FMT_M(MOD_CLIENT_MAIN, "Worker threads capped to %d", MAX_WORKER_THREADS);
            }
        } else if (key == "BUF_SIZE") {
            int buf = std::stoi(value);
            if (buf >= MIN_BUF_SIZE && buf <= MAX_BUF_SIZE) {
                g_config.buf_size = buf;
            } else if (buf < MIN_BUF_SIZE) {
                g_config.buf_size = MIN_BUF_SIZE;
                LOG_WARN_FMT_M(MOD_CLIENT_MAIN, "Buffer size too small, using %d", MIN_BUF_SIZE);
            } else {
                g_config.buf_size = MAX_BUF_SIZE;
                LOG_WARN_FMT_M(MOD_CLIENT_MAIN, "Buffer size capped to %d", MAX_BUF_SIZE);
            }
        } else if (key == "LOG_ENABLE") {
            g_config.log_config.log_enable = (value == "1" || value == "true");
        } else if (key == "LOG_LEVEL") {
            if (value == "DEBUG") {
                g_config.log_config.log_level = LogLevel::DEBUG;
            } else if (value == "INFO") {
                g_config.log_config.log_level = LogLevel::INFO;
            } else if (value == "WARN") {
                g_config.log_config.log_level = LogLevel::WARN;
            } else if (value == "ERROR") {
                g_config.log_config.log_level = LogLevel::LOG_ERROR;
            }
        } else if (key == "LOG_PATH") {
            g_config.log_config.log_path = value;
            if (g_config.log_config.log_path.back() != '/') {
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
                
                g_config.mappings.push_back({public_port, local_port, timeout});
            }
        }
    }

    file.close();
    LOG_DEBUG_FMT_M(MOD_CLIENT_MAIN, "Config loaded:");
    LOG_DEBUG_FMT_M(MOD_CLIENT_MAIN, "  server_ip=%s", g_config.server_ip.c_str());
    LOG_DEBUG_FMT_M(MOD_CLIENT_MAIN, "  server_ctrl_port=%d", g_config.server_ctrl_port);
    LOG_DEBUG_M(MOD_CLIENT_MAIN, "  password=***");
    LOG_DEBUG_FMT_M(MOD_CLIENT_MAIN, "  heartbeat_interval=%ds", g_config.heartbeat_interval);
    LOG_DEBUG_FMT_M(MOD_CLIENT_MAIN, "  reconnect_interval=%ds", g_config.reconnect_interval);
    LOG_DEBUG_FMT_M(MOD_CLIENT_MAIN, "  verify_cert=%s", g_config.verify_cert ? "true" : "false");
    LOG_DEBUG_FMT_M(MOD_CLIENT_MAIN, "  worker_threads=%d", g_config.worker_threads);
    LOG_DEBUG_FMT_M(MOD_CLIENT_MAIN, "  buf_size=%d bytes", g_config.buf_size);
    LOG_DEBUG_M(MOD_CLIENT_MAIN, "  mappings:");
    for (const auto& m : g_config.mappings) {
        LOG_DEBUG_FMT_M(MOD_CLIENT_MAIN, "    public %d -> local %d (timeout=%ds)", m.public_port, m.local_port, m.timeout);
    }
    return true;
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

bool wouldBlock() {
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

void initSSL() {
    SSL_library_init();
    OpenSSL_add_all_algorithms();
    SSL_load_error_strings();
    
    LOG_INFO_FMT_M(MOD_CLIENT_SSL, "OpenSSL version: %s", OPENSSL_VERSION_TEXT);
    
    const SSL_METHOD* method = SSLv23_client_method();
    g_ssl_ctx = SSL_CTX_new(method);
    if (!g_ssl_ctx) {
        LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "Failed to create SSL context, OpenSSL error");
        ERR_print_errors_fp(stderr);
        exit(1);
    }

    SSL_CTX_set_options(g_ssl_ctx, SSL_OP_ALL | SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3);
    SSL_CTX_set_mode(g_ssl_ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);

    if (!g_config.verify_cert) {
        SSL_CTX_set_verify(g_ssl_ctx, SSL_VERIFY_NONE, nullptr);
        LOG_WARN_FMT_M(MOD_CLIENT_SSL, "SSL certificate verification disabled");
    } else {
        SSL_CTX_set_verify(g_ssl_ctx, SSL_VERIFY_PEER, nullptr);
        LOG_INFO_FMT_M(MOD_CLIENT_SSL, "SSL certificate verification enabled");
    }

    LOG_INFO_FMT_M(MOD_CLIENT_SSL, "SSL context initialized successfully");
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
    ERR_free_strings();
    EVP_cleanup();
}

bool sslWrite(const std::string& data) {
    std::lock_guard<std::mutex> lock(g_ssl_mutex);
    if (!g_ssl) return false;

    if (!data.empty()) {
        g_send_buffer.append(data);
    }

    while (!g_send_buffer.empty()) {
        int ret = SSL_write(g_ssl, g_send_buffer.c_str(), (int)g_send_buffer.size());
        if (ret > 0) {
            g_send_buffer.consume(ret);
        } else {
            int err = SSL_get_error(g_ssl, ret);
            if (err == SSL_ERROR_WANT_WRITE) {
                return true;
            }
            return false;
        }
    }
    return true;
}

bool sendMessage(uint16_t type, const std::string& payload) {
    uint16_t type_be = htons(type);
    uint32_t len_be = htonl((uint32_t)payload.size());
    
    std::string msg;
    msg.append((const char*)&type_be, 2);
    msg.append((const char*)&len_be, 4);
    msg.append(payload);

    return sslWrite(msg);
}

bool sendAuth() {
    return sendMessage(MSG_AUTH, g_config.password);
}

bool sendHeartbeat() {
    return sendMessage(MSG_HEARTBEAT, "");
}

bool sendConnect(int public_port) {
    uint16_t port_be = htons((uint16_t)public_port);
    return sendMessage(MSG_CONNECT, std::string((const char*)&port_be, 2));
}

bool sendClose(int conn_id) {
    uint32_t conn_id_be = htonl((uint32_t)conn_id);
    return sendMessage(MSG_CLOSE, std::string((const char*)&conn_id_be, 4));
}

socket_t connectServer() {
    socket_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == INVALID_SOCK) {
        LOG_ERROR_FMT_M(MOD_CLIENT_RECONNECT, "Failed to create socket, errno=%d", errno);
        return INVALID_SOCK;
    }

    sockaddr_in srv_addr;
    memset(&srv_addr, 0, sizeof(srv_addr));
    srv_addr.sin_family = AF_INET;
    srv_addr.sin_port = htons((uint16_t)g_config.server_ctrl_port);
#ifdef _WIN32
    unsigned long addr = inet_addr(g_config.server_ip.c_str());
#else
    in_addr_t addr = inet_addr(g_config.server_ip.c_str());
#endif
    srv_addr.sin_addr.s_addr = addr;

    if (connect(sock, (sockaddr*)&srv_addr, sizeof(srv_addr)) == SOCK_ERROR) {
        LOG_ERROR_FMT_M(MOD_CLIENT_RECONNECT, "Failed to connect to server %s:%d, errno=%d", g_config.server_ip.c_str(), g_config.server_ctrl_port, errno);
        close_socket(sock);
        return INVALID_SOCK;
    }

    setNonBlock(sock);
    
    int buf_size = 262144;
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, (const char*)&buf_size, sizeof(buf_size));
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (const char*)&buf_size, sizeof(buf_size));
    
    int tcp_nodelay = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char*)&tcp_nodelay, sizeof(tcp_nodelay));
    
    LOG_INFO_FMT_M(MOD_CLIENT_RECONNECT, "Connected to server: %s:%d, FD=%d", g_config.server_ip.c_str(), g_config.server_ctrl_port, sock);

    g_ssl = SSL_new(g_ssl_ctx);
    SSL_set_fd(g_ssl, sock);
    SSL_set_mode(g_ssl, SSL_MODE_AUTO_RETRY);
    g_ssl_connected = false;

    return sock;
}

int doSSLConnect() {
    if (!g_ssl || !g_ssl_connected) {
        int ret = SSL_connect(g_ssl);
        if (ret == 1) {
            g_ssl_connected = true;
            LOG_INFO_FMT_M(MOD_CLIENT_SSL, "SSL handshake completed");
            return 1;
        } else {
            int err = SSL_get_error(g_ssl, ret);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                return 0;
            }
            LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL handshake failed: error=%d", err);
            return -1;
        }
    }
    return 1;
}

socket_t connectLocal(int local_port) {
    socket_t sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == INVALID_SOCK) return INVALID_SOCK;

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons((uint16_t)local_port);

    if (connect(sock, (sockaddr*)&addr, sizeof(addr)) == SOCK_ERROR) {
        close_socket(sock);
        return INVALID_SOCK;
    }

    setNonBlock(sock);
    return sock;
}

void closeLocalConnection(int conn_id) {
    std::lock_guard<std::mutex> lock(g_mutex);

    auto it = g_local_conns.find(conn_id);
    if (it != g_local_conns.end()) {
        close_socket(it->second->fd);
        delete it->second;
        g_local_conns.erase(it);
        LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "Local connection closed for conn_id %d", conn_id);
    }
}

void closeTunnel() {
    {
        std::lock_guard<std::mutex> lock(g_ssl_mutex);
        if (g_ssl) {
            SSL_shutdown(g_ssl);
            SSL_free(g_ssl);
            g_ssl = nullptr;
        }
    }
    if (g_tunnel_fd != INVALID_SOCK) {
        close_socket(g_tunnel_fd);
        g_tunnel_fd = INVALID_SOCK;
    }
    g_authenticated = false;
    g_ssl_connected = false;
    g_send_buffer.clear();
    g_recv_buffer.clear();

    // Mark all local connections for cleanup
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto& pair : g_local_conns) {
        pair.second->needs_close = true;
    }
}

void heartbeatWorker() {
    while (g_running) {
        std::this_thread::sleep_for(std::chrono::seconds(g_config.heartbeat_interval));
        
        if (g_authenticated) {
            g_need_heartbeat = true;
        }
    }
}

void handleAuthAck(const std::string& payload) {
    if (payload.size() >= 1 && payload[0] == 1) {
        g_authenticated = true;
        LOG_INFO_FMT_M(MOD_CLIENT_AUTH, "Authentication successful");
    } else {
        LOG_ERROR_FMT_M(MOD_CLIENT_AUTH, "Authentication failed!");
        g_authenticated = false;
    }
}

void handleHeartbeatAck() {
    LOG_DEBUG_FMT_M(MOD_CLIENT_HEARTBEAT, "Heartbeat acknowledged");
}

void handleConnect(const std::string& payload) {
    if (payload.size() < 6) return;

    uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
    uint16_t public_port = ntohs(*(uint16_t*)(payload.c_str() + 4));

    int local_port = -1;
    for (const auto& m : g_config.mappings) {
        if (m.public_port == public_port) {
            local_port = m.local_port;
            break;
        }
    }

    if (local_port != -1) {
        socket_t local_fd = connectLocal(local_port);
        if (local_fd != INVALID_SOCK) {
            LocalConnection* lc = new LocalConnection();
            lc->fd = local_fd;
            lc->conn_id = conn_id;
            lc->public_port = public_port;
            lc->local_port = local_port;
            lc->last_active = getTimestamp();
            lc->busy = false;
            lc->needs_close = false;

            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_local_conns[conn_id] = lc;
            }

            std::string ack_payload;
            ack_payload += (char)1;
            uint32_t conn_id_be = htonl(conn_id);
            ack_payload.append((const char*)&conn_id_be, 4);
            sendMessage(MSG_CONNECT_ACK, ack_payload);

            LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "Connected to local service: %d (conn_id=%d, public %d)", local_port, conn_id, public_port);
        } else {
            std::string ack_payload;
            ack_payload += (char)0;
            uint32_t conn_id_be = htonl(conn_id);
            ack_payload.append((const char*)&conn_id_be, 4);
            sendMessage(MSG_CONNECT_ACK, ack_payload);

            sendClose(conn_id);
        }
    }
}

void handleConnectAck(const std::string& payload) {
    if (payload.size() < 5) return;

    bool success = (payload[0] == 1);
    uint32_t conn_id = ntohl(*(uint32_t*)(payload.c_str() + 1));

    if (success) {
        LOG_INFO_FMT_M(MOD_CLIENT_LOCALPORT, "Connect ack: conn_id=%d", conn_id);
    } else {
        LOG_ERROR_FMT_M(MOD_CLIENT_LOCALPORT, "Connect failed for conn_id=%d", conn_id);
    }
}

void handleData(const std::string& payload) {
    if (payload.size() < 4) return;

    uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
    std::string data = payload.substr(4);

    std::lock_guard<std::mutex> lock(g_mutex);

    auto it = g_local_conns.find(conn_id);
    if (it != g_local_conns.end()) {
        LocalConnection* lc = it->second;
        lc->send_buffer.append(data);
        lc->last_active = getTimestamp();

        while (!lc->send_buffer.empty()) {
            int ret = send(lc->fd, lc->send_buffer.c_str(), (int)lc->send_buffer.size(), 0);
            if (ret > 0) {
                lc->send_buffer.consume(ret);
            } else if (ret == 0 || !wouldBlock()) {
                lc->needs_close = true;
                break;
            } else {
                break;
            }
        }
    }
}

void handleClose(const std::string& payload) {
    if (payload.size() < 4) return;

    uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());

    std::lock_guard<std::mutex> lock(g_mutex);
    auto it = g_local_conns.find(conn_id);
    if (it != g_local_conns.end()) {
        it->second->needs_close = true;
    }
}

void processServerData() {
    while (g_recv_buffer.size() >= 6) {
        uint16_t type = ntohs(*(uint16_t*)g_recv_buffer.c_str());
        uint32_t len = ntohl(*(uint32_t*)(g_recv_buffer.c_str() + 2));

        if (g_recv_buffer.size() < 6 + len) {
            break;
        }

        std::string payload = g_recv_buffer.substr(6, len);
        g_recv_buffer.consume(6 + len);

        switch (type) {
            case MSG_AUTH_ACK:
                handleAuthAck(payload);
                break;
            case MSG_HEARTBEAT_ACK:
                handleHeartbeatAck();
                break;
            case MSG_CONNECT:
                handleConnect(payload);
                break;
            case MSG_CONNECT_ACK:
                handleConnectAck(payload);
                break;
            case MSG_DATA:
                handleData(payload);
                break;
            case MSG_CLOSE:
                handleClose(payload);
                break;
        }
    }
}

void signalHandler(int sig) {
    g_running = false;
#ifdef _WIN32
    if (g_tray_icon) {
        PostQuitMessage(0);
    }
#endif
    LOG_INFO_FMT_M(MOD_CLIENT_MAIN, "Received signal %d, shutting down...", sig);
}

int main(int argc, char *argv[]) {
    std::string config_file = "config.ini";
    if (argc > 1) {
        config_file = argv[1];
    }
    loadConfig(config_file);

    g_logger = new Logger("Client");
    g_logger->init(g_config.log_config);

    LOG_INFO_FMT_M(MOD_CLIENT_MAIN, "ChireNat Client starting...");
    LOG_INFO_FMT_M(MOD_CLIENT_MAIN, "Config loaded, log_enable=%d, log_level=%d", g_config.log_config.log_enable, (int)g_config.log_config.log_level);

#ifdef _WIN32
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        LOG_ERROR_FMT_M(MOD_CLIENT_MAIN, "WSAStartup failed, error=%d", WSAGetLastError());
        return 1;
    }
    LOG_INFO_FMT_M(MOD_CLIENT_MAIN, "Winsock initialized successfully, version=%d.%d", LOBYTE(wsaData.wVersion), HIBYTE(wsaData.wVersion));
#else
    signal(SIGINT, signalHandler);
    signal(SIGTERM, signalHandler);
#endif

    LOG_INFO_FMT_M(MOD_CLIENT_SSL, "Initializing SSL context...");
    initSSL();

    g_thread_pool = new ThreadPool(g_config.worker_threads);
    LOG_INFO_FMT_M(MOD_CLIENT_MAIN, "Thread pool created with %d workers", g_config.worker_threads);

    std::thread heartbeat_thread(heartbeatWorker);
    LOG_INFO_FMT_M(MOD_CLIENT_HEARTBEAT, "Heartbeat worker thread started, interval=%ds", g_config.heartbeat_interval);

    LOG_INFO_FMT_M(MOD_CLIENT_MAIN, "ChireNat Client started, connecting to %s:%d", g_config.server_ip.c_str(), g_config.server_ctrl_port);

#ifdef _WIN32
    g_tray_icon = new TrayIcon();
    std::string icon_path = "../../assets/logo.png";
    if (g_tray_icon->init(icon_path)) {
        LOG_INFO_FMT_M(MOD_CLIENT_MAIN, "System tray icon initialized");
    } else {
        LOG_WARN_FMT_M(MOD_CLIENT_MAIN, "Failed to initialize system tray icon, using default");
    }

    std::thread network_thread([]() {
#endif
    while (g_running) {
        if (g_tunnel_fd == INVALID_SOCK) {
            if (g_ssl) {
                SSL_free(g_ssl);
                g_ssl = nullptr;
            }
            
            LOG_INFO_FMT_M(MOD_CLIENT_RECONNECT, "Attempting to connect to server: %s:%d", g_config.server_ip.c_str(), g_config.server_ctrl_port);
            g_tunnel_fd = connectServer();
            g_authenticated = false;
            g_ssl_connected = false;
            g_send_buffer.clear();
            g_recv_buffer.clear();
            g_ssl_connect_start = getTimestamp();
            
            if (g_tunnel_fd == INVALID_SOCK) {
                LOG_WARN_FMT_M(MOD_CLIENT_RECONNECT, "Connection failed, retrying in %ds...", g_config.reconnect_interval);
                sleep_sec(g_config.reconnect_interval);
                continue;
            }
            LOG_INFO_FMT_M(MOD_CLIENT_SSL, "Connected to server, performing SSL handshake...");
        }
        
        if (!g_ssl_connected && getTimestamp() - g_ssl_connect_start > 10) {
            LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL handshake timeout after 10s, reconnecting...");
            closeTunnel();
            continue;
        }

        fd_set read_fds;
        fd_set write_fds;
        FD_ZERO(&read_fds);
        FD_ZERO(&write_fds);
        
        FD_SET(g_tunnel_fd, &read_fds);
        
        bool need_write = !g_ssl_connected || !g_send_buffer.empty() || g_need_heartbeat;
        if (need_write) {
            FD_SET(g_tunnel_fd, &write_fds);
        }

        socket_t max_fd = g_tunnel_fd;
        bool has_local_write = false;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            for (const auto& pair : g_local_conns) {
                FD_SET(pair.second->fd, &read_fds);
                if (!pair.second->send_buffer.empty()) {
                    FD_SET(pair.second->fd, &write_fds);
                    has_local_write = true;
                }
                if (pair.second->fd > max_fd) {
                    max_fd = pair.second->fd;
                }
            }
        }

        timeval timeout;
        if (!g_ssl_connected || g_need_heartbeat || !g_send_buffer.empty() || has_local_write) {
            timeout.tv_sec = 0;
            timeout.tv_usec = 100000;
        } else {
            timeout.tv_sec = (g_config.heartbeat_interval < 1) ? g_config.heartbeat_interval : 1;
            timeout.tv_usec = 0;
        }

        int ret = select((int)(max_fd + 1), &read_fds, &write_fds, nullptr, &timeout);
        if (ret <= 0) {
            if (ret == 0) continue;
            LOG_ERROR_FMT_M(MOD_CLIENT_MAIN, "Select error, errno=%d, reconnecting...", errno);
            closeTunnel();
            continue;
        }

        if (FD_ISSET(g_tunnel_fd, &write_fds)) {
            if (!g_ssl_connected) {
                int ssl_ret = doSSLConnect();
                if (ssl_ret == -1) {
                    closeTunnel();
                    continue;
                } else if (ssl_ret == 1) {
                    if (!sendAuth()) {
                        LOG_ERROR_FMT_M(MOD_CLIENT_AUTH, "Auth send failed");
                        closeTunnel();
                        continue;
                    }
                    LOG_INFO_FMT_M(MOD_CLIENT_AUTH, "Authentication sent to server");
                }
            } else {
                bool ssl_error = false;
                {
                    std::lock_guard<std::mutex> lock(g_ssl_mutex);
                    while (!g_send_buffer.empty() && g_ssl) {
                        if (!g_ssl_connected) {
                            LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL not connected, cannot send");
                            ssl_error = true;
                            break;
                        }
                        
                        size_t send_size = (g_send_buffer.size() > 8192) ? 8192 : g_send_buffer.size();
                        int ssl_ret = SSL_write(g_ssl, g_send_buffer.c_str(), (int)send_size);
                        if (ssl_ret > 0) {
                            g_send_buffer.consume(ssl_ret);
                        } else {
                            int err = SSL_get_error(g_ssl, ssl_ret);
                            if (err == SSL_ERROR_WANT_WRITE) {
                                break;
                            }
                            if (err == SSL_ERROR_ZERO_RETURN) {
                                LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL connection closed by peer");
                                ssl_error = true;
                                break;
                            }
                            unsigned long ssl_err_code = ERR_get_error();
                            char ssl_err_buf[256];
                            ERR_error_string_n(ssl_err_code, ssl_err_buf, sizeof(ssl_err_buf));
                            LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL write error: error=%d, code=%lu, msg=%s, buffer_size=%d", err, ssl_err_code, ssl_err_buf, (int)g_send_buffer.size());
                            
                            if (err == SSL_ERROR_SSL) {
                                ERR_clear_error();
                                std::this_thread::sleep_for(std::chrono::microseconds(50));
                                ssl_ret = SSL_write(g_ssl, g_send_buffer.c_str(), (int)(send_size > 1024 ? 1024 : send_size));
                                if (ssl_ret > 0) {
                                    LOG_WARN_FMT_M(MOD_CLIENT_SSL, "SSL write recovery successful with smaller chunk");
                                    g_send_buffer.consume(ssl_ret);
                                    continue;
                                }
                            }
                            
                            ssl_error = true;
                            break;
                        }
                    }
                }
                if (ssl_error) {
                    LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL write error occurred, closing tunnel and reconnecting");
                    closeTunnel();
                    continue;
                }

                if (g_need_heartbeat && g_ssl_connected) {
                    sendHeartbeat();
                    g_need_heartbeat = false;
                    LOG_DEBUG_FMT_M(MOD_CLIENT_HEARTBEAT, "Heartbeat sent to server");
                }
            }
        }

        if (FD_ISSET(g_tunnel_fd, &read_fds)) {
            if (!g_ssl_connected) {
                int ssl_ret = doSSLConnect();
                if (ssl_ret == -1) {
                    closeTunnel();
                    continue;
                } else if (ssl_ret == 1) {
                    if (!sendAuth()) {
                        LOG_ERROR_FMT_M(MOD_CLIENT_AUTH, "Auth send failed");
                        closeTunnel();
                        continue;
                    }
                    LOG_INFO_FMT_M(MOD_CLIENT_AUTH, "Authentication sent to server");
                }
            } else {
                char buf[DEFAULT_BUF_SIZE];
                int ssl_ret = 0;
                bool read_error = false;
                int read_err = 0;
                {
                    std::lock_guard<std::mutex> lock(g_ssl_mutex);
                    if (!g_ssl) {
                        read_error = true;
                    } else {
                        ssl_ret = SSL_read(g_ssl, buf, sizeof(buf));
                        if (ssl_ret > 0) {
                            g_recv_buffer.append(buf, ssl_ret);
                            LOG_DEBUG_FMT_M(MOD_CLIENT_SSL, "SSL read %d bytes from server", ssl_ret);
                        } else {
                            int err = SSL_get_error(g_ssl, ssl_ret);
                            if (err == SSL_ERROR_WANT_READ) {
                                ssl_ret = 0;
                            } else {
                                read_error = true;
                                read_err = err;
                            }
                        }
                    }
                }

                if (read_error) {
                    if (read_err == SSL_ERROR_ZERO_RETURN) {
                        LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "Server disconnected");
                    } else {
                        LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL read error: error=%d", read_err);
                    }
                    closeTunnel();
                    continue;
                }

                if (ssl_ret > 0) {
                    processServerData();

                    bool flush_error = false;
                    {
                        std::lock_guard<std::mutex> lock(g_ssl_mutex);
                        while (!g_send_buffer.empty() && g_ssl) {
                            size_t send_size = (g_send_buffer.size() > 8192) ? 8192 : g_send_buffer.size();
                            int ssl_ret2 = SSL_write(g_ssl, g_send_buffer.c_str(), (int)send_size);
                            if (ssl_ret2 > 0) {
                                g_send_buffer.consume(ssl_ret2);
                            } else {
                                int err = SSL_get_error(g_ssl, ssl_ret2);
                                if (err == SSL_ERROR_WANT_WRITE) {
                                    break;
                                }
                                if (err == SSL_ERROR_ZERO_RETURN) {
                                    LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL connection closed by peer");
                                    flush_error = true;
                                    break;
                                }
                                unsigned long ssl_err_code = ERR_get_error();
                                char ssl_err_buf[256];
                                ERR_error_string_n(ssl_err_code, ssl_err_buf, sizeof(ssl_err_buf));
                                LOG_ERROR_FMT_M(MOD_CLIENT_SSL, "SSL write error after read: error=%d, code=%lu, msg=%s", err, ssl_err_code, ssl_err_buf);
                                
                                if (err == SSL_ERROR_SSL) {
                                    ERR_clear_error();
                                    std::this_thread::sleep_for(std::chrono::microseconds(50));
                                    ssl_ret2 = SSL_write(g_ssl, g_send_buffer.c_str(), (int)(send_size > 1024 ? 1024 : send_size));
                                    if (ssl_ret2 > 0) {
                                        LOG_WARN_FMT_M(MOD_CLIENT_SSL, "SSL write recovery successful with smaller chunk");
                                        g_send_buffer.consume(ssl_ret2);
                                        continue;
                                    }
                                }
                                
                                flush_error = true;
                                break;
                            }
                        }
                    }
                    if (flush_error) {
                        closeTunnel();
                        continue;
                    }
                }
            }
        }

        for (auto it = g_local_conns.begin(); it != g_local_conns.end();) {
            LocalConnection* lc = it->second;
            int conn_id = lc->conn_id;

            // Deferred cleanup: only clean up when not busy and send_buffer is empty
            if (lc->needs_close && !lc->busy && lc->send_buffer.empty()) {
                close_socket(lc->fd);
                delete lc;
                it = g_local_conns.erase(it);
                if (g_ssl_connected) {
                    sendClose(conn_id);
                }
                continue;
            }

            if (lc->busy) {
                ++it;
                continue;
            }

            // Write path - main thread (no thread pool)
            if (FD_ISSET(lc->fd, &write_fds) && !lc->send_buffer.empty()) {
                while (!lc->send_buffer.empty()) {
                    int ret = send(lc->fd, lc->send_buffer.c_str(), (int)lc->send_buffer.size(), 0);
                    if (ret > 0) {
                        lc->send_buffer.consume(ret);
                        lc->last_active = getTimestamp();
                    } else if (ret == 0 || !wouldBlock()) {
                        lc->needs_close = true;
                        break;
                    } else {
                        break;
                    }
                }
            }

            // Read path - thread pool (append to g_send_buffer, main thread sends)
            if (FD_ISSET(lc->fd, &read_fds)) {
                lc->busy = true;
                int buf_size = g_config.buf_size;
                int local_conn_id = conn_id;
                g_thread_pool->enqueue([lc, local_conn_id, buf_size] {
                    std::vector<char> buf(buf_size);
                    int total_read = 0;
                    bool is_closing = false;
                    
                    while (true) {
                        int n = recv(lc->fd, buf.data() + total_read, (int)(buf.size() - total_read), 0);
                        if (n <= 0) {
                            if (n == 0 || !wouldBlock()) {
                                is_closing = true;
                            }
                            break;
                        }
                        total_read += n;
                        if (total_read >= (int)buf.size()) {
                            break;
                        }
                    }
                    
                    if (total_read > 0 && g_ssl_connected) {
                        lc->last_active = getTimestamp();
                        uint32_t conn_id_be = htonl((uint32_t)local_conn_id);
                        std::string msg;
                        uint16_t type_be = htons((uint16_t)MSG_DATA);
                        uint32_t len_be = htonl((uint32_t)(4 + total_read));
                        msg.append((const char*)&type_be, 2);
                        msg.append((const char*)&len_be, 4);
                        msg.append((const char*)&conn_id_be, 4);
                        msg.append(buf.data(), total_read);
                        
                        {
                            std::lock_guard<std::mutex> lock(g_ssl_mutex);
                            if (g_ssl_connected) {
                                g_send_buffer.append(msg);
                            }
                        }
                    }
                    
                    if (is_closing) {
                        lc->needs_close = true;
                    }
                    
                    lc->busy = false;
                });
            }

            ++it;
        }
    }

#ifdef _WIN32
    });
    g_tray_icon->runMessageLoop();
    network_thread.join();
#else
    heartbeat_thread.join();
#endif

    delete g_thread_pool;
    g_thread_pool = nullptr;

    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto& pair : g_local_conns) {
        close_socket(pair.second->fd);
        delete pair.second;
    }
    g_local_conns.clear();

    if (g_tunnel_fd != INVALID_SOCK) {
        close_socket(g_tunnel_fd);
    }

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
