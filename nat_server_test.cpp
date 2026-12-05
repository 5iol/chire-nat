#include <iostream>
#include <cstring>
#include <map>
#include <vector>
#include <string>
#include <mutex>
#include <chrono>
#include <algorithm>
#include <thread>
#include <queue>
#include <set>
#include <condition_variable>
#include <functional>
#include <atomic>
#include <sstream>
#include <csignal>
#include <cstdlib>
#include <cerrno>

#include <chirenat/thread_pool.h>
#include <chirenat/logger.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "crypt32.lib")
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/select.h>
#include <signal.h>
#include <execinfo.h>
#endif

#include <chirenat/openssl_compat.h>
#include <openssl/x509.h>

#define CTRL_PORT 9000
#define DEFAULT_PASSWORD "chirenat_pass"
#define MAX_CONNECTIONS 1024
#define MAX_WORKER_THREADS 20
#define DEFAULT_WORKER_THREADS 4
#define DEFAULT_BUF_SIZE 65536
#define MAX_BUF_SIZE 1048576
#define MIN_BUF_SIZE 4096
#define DEFAULT_API_PORT 8000
#define HTTP_TIMEOUT 10

typedef enum {
    MSG_AUTH = 0x01,
    MSG_AUTH_ACK = 0x02,
    MSG_HEARTBEAT = 0x03,
    MSG_HEARTBEAT_ACK = 0x04,
    MSG_CONNECT = 0x05,
    MSG_CONNECT_ACK = 0x06,
    MSG_DATA = 0x07,
    MSG_CLOSE = 0x08,
    MSG_MAPPING_CONFIG = 0x09
} MessageType;

struct PortMapping {
    int public_port;
    int local_port;
    int timeout;
    int mapping_id;
    std::string local_host;
    std::string protocol;
};

struct TunnelMapping {
    int mapping_id;
    int tunnel_port;
    int local_port;
    std::string local_host;
    std::string protocol;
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
    
    void append(const char* src, size_t len) {
        data.append(src, len);
    }
    
    void append(const std::string& str) {
        data.append(str);
    }
    
    void append(const Buffer& other) {
        if (other.read_pos < other.data.size()) {
            data.append(other.data.substr(other.read_pos));
        }
    }
    
    void clear() {
        data.clear();
        read_pos = 0;
    }
    
    void consume(size_t len) {
        if (len > size()) {
            // 防止越界消费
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
    
    std::string substr(size_t pos, size_t len) const {
        // 添加边界检查
        if (read_pos + pos >= data.size()) return "";
        size_t actual_len = (read_pos + pos + len > data.size()) ? (data.size() - read_pos - pos) : len;
        return data.substr(read_pos + pos, actual_len);
    }
};

struct Config {
    std::string password;
    std::vector<PortMapping> mappings;
    int heartbeat_interval;
    int heartbeat_timeout;
    int auth_timeout;
    int worker_threads;
    int buf_size;
    LogConfig log_config;
    bool use_token_auth;
    std::string api_server_url;
    int api_server_port;
    std::string api_key;
};

struct ClientTunnel;

struct UserConnection {
    int fd = -1;
    int conn_id = -1;
    int public_port = 0;
    uint64_t last_active = 0;
    Buffer send_buffer;
    Buffer pending_data;  // Data pending when send buffer is full
    std::atomic<bool> busy{false};
    std::atomic<bool> needs_close{false};
    std::atomic<bool> buffer_full{false};  // Send buffer is full, stop reading
    ClientTunnel* tunnel = nullptr;
    
    UserConnection() = default;
    ~UserConnection() = default;
    
    // 禁止拷贝
    UserConnection(const UserConnection&) = delete;
    UserConnection& operator=(const UserConnection&) = delete;
};

struct ClientTunnel {
    int fd = -1;
    SSL* ssl = nullptr;
    std::string client_ip;
    bool authenticated = false;
    uint64_t connect_time = 0;
    bool ssl_connected = false;
    uint64_t last_heartbeat = 0;
    uint64_t last_active = 0;
    Buffer recv_buffer;
    Buffer send_buffer;
    std::vector<UserConnection*> user_conns;
    std::atomic<bool> closing{false};
    std::atomic<bool> pending_delete{false};
    std::atomic<int> active_workers{0};
    std::vector<TunnelMapping> tunnel_mappings;
    
    ClientTunnel() = default;
    ~ClientTunnel() = default;
    
    // 禁止拷贝
    ClientTunnel(const ClientTunnel&) = delete;
    ClientTunnel& operator=(const ClientTunnel&) = delete;
};

struct TokenVerifyResult {
    bool valid;
    int user_id;
    std::string username;
    std::vector<TunnelMapping> mappings;
    std::string message;
};

static Config g_config;
static std::map<int, ClientTunnel*> g_tunnels;
static std::map<int, int> g_port_to_tunnel;
static std::vector<std::pair<int, int>> g_pending_conns;
static std::map<int, int> g_listen_fd_to_port;
static std::map<int, int> g_port_to_listen_fd;  // 反向映射：port -> listen_fd
static std::map<int, UserConnection*> g_user_fd_to_conn;
static std::map<int, UserConnection*> g_conn_id_to_conn;
static std::map<int, std::vector<TunnelMapping>> g_tunnel_mappings;
static fd_set g_master_read, g_master_write;
static int g_max_fd = 0;
static ThreadPool* g_thread_pool = nullptr;
static std::mutex g_tunnel_mutex;
static std::mutex g_pending_write_mutex;
static std::mutex g_map_mutex;  // 保护全局映射表的访问
static std::mutex g_pending_close_mutex;  // 保护待关闭fd列表
static std::mutex g_pending_read_mutex;  // 保护待读取fd列表
static std::set<int> g_pending_write_fds;
static std::set<int> g_pending_close_fds;  // 待关闭的fd集合
static std::set<int> g_pending_read_fds;  // 待重新加入读取集合的fd
static int g_next_conn_id = 1;
Logger* g_logger = nullptr;
std::atomic<bool> g_log_enabled(false);
std::atomic<int> g_log_level(1);

uint64_t getTimestamp() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

bool wouldBlock() {
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

void close_socket(int fd) {
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}

void setNonBlocking(int fd) {
#ifdef _WIN32
    u_long mode = 1;
    ioctlsocket(fd, FIONBIO, &mode);
#else
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
}

void addPendingWriteFd(int fd) {
    std::lock_guard<std::mutex> lock(g_pending_write_mutex);
    g_pending_write_fds.insert(fd);
}

void removePendingWriteFd(int fd) {
    std::lock_guard<std::mutex> lock(g_pending_write_mutex);
    g_pending_write_fds.erase(fd);
}

void processPendingWriteFds() {
    std::lock_guard<std::mutex> lock(g_pending_write_mutex);
    for (int fd : g_pending_write_fds) {
        FD_SET(fd, &g_master_write);
        if (fd > g_max_fd) g_max_fd = fd;
    }
    g_pending_write_fds.clear();
}

void addPendingReadFd(int fd) {
    std::lock_guard<std::mutex> lock(g_pending_read_mutex);
    g_pending_read_fds.insert(fd);
}

void processPendingReadFds() {
    std::lock_guard<std::mutex> lock(g_pending_read_mutex);
    for (int fd : g_pending_read_fds) {
        FD_SET(fd, &g_master_read);
        if (fd > g_max_fd) g_max_fd = fd;
    }
    g_pending_read_fds.clear();
}

void addPendingCloseFd(int fd) {
    std::lock_guard<std::mutex> lock(g_pending_close_mutex);
    g_pending_close_fds.insert(fd);
}

void processPendingCloseFds() {
    std::set<int> fds_to_close;
    {
        std::lock_guard<std::mutex> lock(g_pending_close_mutex);
        fds_to_close = g_pending_close_fds;
        g_pending_close_fds.clear();
    }
    
    std::set<int> remaining_fds;  // Fds that are still busy, need to wait
    for (int fd : fds_to_close) {
        // Remove from fd_set immediately to prevent repeated processing
        FD_CLR(fd, &g_master_read);
        FD_CLR(fd, &g_master_write);
        
        // Check if connection is still busy (lambda is still running)
        UserConnection* uc = nullptr;
        int conn_id = -1;
        ClientTunnel* tunnel = nullptr;
        bool can_cleanup = true;
        
        {
            std::lock_guard<std::mutex> lock(g_map_mutex);
            auto conn_it = g_user_fd_to_conn.find(fd);
            if (conn_it != g_user_fd_to_conn.end()) {
                uc = conn_it->second;
                conn_id = uc->conn_id;
                tunnel = uc->tunnel;
                
                // If still busy, mark for close but don't delete yet
                if (uc->busy) {
                    uc->needs_close = true;
                    can_cleanup = false;
                    // Put back in pending list for next round
                    remaining_fds.insert(fd);
                }
                
                // If not busy, remove from maps immediately
                if (can_cleanup) {
                    g_user_fd_to_conn.erase(fd);
                    g_conn_id_to_conn.erase(conn_id);
                    
                    // Remove from tunnel's user_conns
                    if (tunnel) {
                        auto& user_conns = tunnel->user_conns;
                        user_conns.erase(
                            std::remove(user_conns.begin(), user_conns.end(), uc),
                            user_conns.end()
                        );
                    }
                }
            }
        }
        
        if (can_cleanup && uc) {
            // Close the socket outside the lock
            close_socket(fd);
            
            // Delete the connection
            LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Force cleaned connection in processPendingCloseFds: conn_id=%d, fd=%d", conn_id, fd);
            delete uc;
        }
    }
    
    // Add back busy fds for next round
    if (!remaining_fds.empty()) {
        std::lock_guard<std::mutex> lock(g_pending_close_mutex);
        for (int fd : remaining_fds) {
            g_pending_close_fds.insert(fd);
        }
    }
}

std::string urlEncode(const std::string& value) {
    std::string result;
    for (char c : value) {
        if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') {
            result += c;
        } else {
            char buf[4];
            snprintf(buf, sizeof(buf), "%%%02X", (unsigned char)c);
            result += buf;
        }
    }
    return result;
}

std::string extractJsonValue(const std::string& json, const std::string& key) {
    std::string search_key = "\"" + key + "\"";
    size_t pos = json.find(search_key);
    if (pos == std::string::npos) return "";
    
    pos = json.find(":", pos + search_key.length());
    if (pos == std::string::npos) return "";
    pos++;
    
    while (pos < json.length() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\n' || json[pos] == '\r')) {
        pos++;
    }
    
    if (pos >= json.length()) return "";
    
    if (json[pos] == '"') {
        pos++;
        size_t end = json.find('"', pos);
        if (end == std::string::npos) return "";
        return json.substr(pos, end - pos);
    } else if (json[pos] == 't' || json[pos] == 'f') {
        if (json.substr(pos, 4) == "true") return "true";
        if (json.substr(pos, 5) == "false") return "false";
        return "";
    } else if (json[pos] == 'n') {
        if (json.substr(pos, 4) == "null") return "";
        return "";
    } else {
        size_t end = pos;
        while (end < json.length() && json[end] != ',' && json[end] != '}' && json[end] != ']') {
            end++;
        }
        return json.substr(pos, end - pos);
    }
}

bool parseMappingsFromJson(const std::string& json, std::vector<TunnelMapping>& mappings) {
    size_t mappings_pos = json.find("\"mappings\"");
    if (mappings_pos == std::string::npos) return false;
    
    size_t array_start = json.find('[', mappings_pos);
    if (array_start == std::string::npos) return false;
    
    size_t array_end = json.find(']', array_start);
    if (array_end == std::string::npos) return false;
    
    std::string mappings_array = json.substr(array_start, array_end - array_start + 1);
    
    size_t pos = 1;
    while (pos < mappings_array.length()) {
        size_t obj_start = mappings_array.find('{', pos);
        if (obj_start == std::string::npos || obj_start >= array_end - array_start) break;
        
        size_t obj_end = mappings_array.find('}', obj_start);
        if (obj_end == std::string::npos) break;
        
        std::string obj = mappings_array.substr(obj_start, obj_end - obj_start + 1);
        
        TunnelMapping m;
        std::string id_str = extractJsonValue(obj, "id");
        std::string tunnel_port_str = extractJsonValue(obj, "tunnel_port");
        std::string local_port_str = extractJsonValue(obj, "local_port");
        std::string local_host = extractJsonValue(obj, "local_host");
        std::string protocol = extractJsonValue(obj, "protocol");
        
        if (!id_str.empty()) m.mapping_id = atoi(id_str.c_str());
        if (!tunnel_port_str.empty()) m.tunnel_port = atoi(tunnel_port_str.c_str());
        if (!local_port_str.empty()) m.local_port = atoi(local_port_str.c_str());
        if (!local_host.empty()) m.local_host = local_host;
        if (!protocol.empty()) m.protocol = protocol;
        
        mappings.push_back(m);
        
        pos = obj_end + 1;
    }
    
    return true;
}

bool verifyTokenViaAPI(const std::string& token, TokenVerifyResult& result) {
    std::string api_host = g_config.api_server_url;
    int api_port = g_config.api_server_port;
    
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Failed to create socket for API call, errno=%d", errno);
        return false;
    }
    
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)api_port);
    
#ifdef _WIN32
    unsigned long ip = inet_addr(api_host.c_str());
    if (ip == INADDR_NONE) {
        struct hostent* he = gethostbyname(api_host.c_str());
        if (he) {
            memcpy(&addr.sin_addr, he->h_addr_list[0], he->h_length);
        } else {
            LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Invalid API host: %s", api_host.c_str());
            close_socket(sock);
            return false;
        }
    } else {
        addr.sin_addr.s_addr = ip;
    }
#else
    in_addr_t ip = inet_addr(api_host.c_str());
    if (ip == INADDR_NONE) {
        struct addrinfo hints, *res = nullptr;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;

        std::string port_str = std::to_string(api_port);
        int gai_ret = getaddrinfo(api_host.c_str(), port_str.c_str(), &hints, &res);
        if (gai_ret != 0 || res == nullptr) {
            LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "getaddrinfo failed for host %s: %s",
                            api_host.c_str(), gai_strerror(gai_ret));
            close_socket(sock);
            return false;
        }
        memcpy(&addr, res->ai_addr, (socklen_t)std::min((size_t)sizeof(addr), (size_t)res->ai_addrlen));
        freeaddrinfo(res);
    } else {
        addr.sin_addr.s_addr = ip;
    }
#endif
    
    fd_set write_fds;
    FD_ZERO(&write_fds);
    FD_SET(sock, &write_fds);
    
    struct timeval tv;
    tv.tv_sec = HTTP_TIMEOUT;
    tv.tv_usec = 0;
    
    int ret = select(sock + 1, nullptr, &write_fds, nullptr, &tv);
    if (ret <= 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "API connection timeout or failed");
        close_socket(sock);
        return false;
    }
    
    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Failed to connect to API server %s:%d, errno=%d", api_host.c_str(), api_port, errno);
        close_socket(sock);
        return false;
    }
    
    std::string post_data = "{\"token\":\"" + token + "\"}";
    
    std::string request = "POST /api/tunnels/verify HTTP/1.1\r\n";
    request += "Host: " + api_host + ":" + std::to_string(api_port) + "\r\n";
    request += "Content-Type: application/json\r\n";
    request += "Content-Length: " + std::to_string(post_data.length()) + "\r\n";
    request += "x-api-key: " + g_config.api_key + "\r\n";
    request += "Connection: close\r\n\r\n";
    request += post_data;
    
    size_t total_sent = 0;
    while (total_sent < request.length()) {
        size_t remaining = request.length() - total_sent;
        int sent = send(sock, request.c_str() + total_sent, (int)remaining, 0);
        if (sent <= 0) {
            LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Failed to send API request, errno=%d", errno);
            close_socket(sock);
            return false;
        }
        total_sent += sent;
    }
    
    std::string response;
    char buf[4096];
    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(sock, &read_fds);
    
    struct timeval read_tv;
    read_tv.tv_sec = HTTP_TIMEOUT;
    read_tv.tv_usec = 0;
    
    while (true) {
        ret = select(sock + 1, &read_fds, nullptr, nullptr, &read_tv);
        if (ret <= 0) break;
        
        int n = recv(sock, buf, sizeof(buf) - 1, 0);
        if (n <= 0) break;
        buf[n] = '\0';
        response.append(buf, n);
        
        if (response.find("\r\n\r\n") != std::string::npos) {
            size_t content_length_pos = response.find("Content-Length:");
            if (content_length_pos == std::string::npos) {
                content_length_pos = response.find("content-length:");
            }
            if (content_length_pos != std::string::npos) {
                size_t cl_end = response.find("\r\n", content_length_pos);
                std::string cl_str = response.substr(content_length_pos + 15, cl_end - content_length_pos - 15);
                int content_length = atoi(cl_str.c_str());
                
                size_t body_start = response.find("\r\n\r\n") + 4;
                int received_body = (int)(response.length() - body_start);
                if (received_body >= content_length) break;
            } else {
                break;
            }
        }
    }
    
    close_socket(sock);
    
    size_t body_start = response.find("\r\n\r\n");
    if (body_start != std::string::npos) {
        std::string body = response.substr(body_start + 4);
        
        std::string status_line = response.substr(0, response.find("\r\n"));
        if (status_line.find("200") == std::string::npos) {
            LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "API returned error: %s", status_line.c_str());
            result.valid = false;
            result.message = "API error: " + status_line;
            return true;
        }
        
        std::string valid_str = extractJsonValue(body, "valid");
        result.valid = (valid_str == "true");
        
        if (result.valid) {
            std::string user_id_str = extractJsonValue(body, "user_id");
            if (!user_id_str.empty()) result.user_id = atoi(user_id_str.c_str());
            result.username = extractJsonValue(body, "username");
            result.message = extractJsonValue(body, "message");
            
            parseMappingsFromJson(body, result.mappings);
            
            LOG_INFO_FMT_M(MOD_SERVER_AUTH, "Token verified: user=%s, mappings=%d", 
                result.username.c_str(), (int)result.mappings.size());
        } else {
            result.message = extractJsonValue(body, "message");
            LOG_WARN_FMT_M(MOD_SERVER_AUTH, "Token verification failed: %s", result.message.c_str());
        }
        
        return true;
    }
    
    LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Invalid API response format");
    result.valid = false;
    result.message = "Invalid response";
    return false;
}

void initSSL() {
    chirenat::openssl::init();
}

SSL_CTX* createSSLContext() {
    const SSL_METHOD* method = TLS_server_method();
    SSL_CTX* ctx = SSL_CTX_new(method);
    if (!ctx) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Failed to create SSL context, OpenSSL error");
        return nullptr;
    }

    SSL_CTX_set_options(ctx, SSL_OP_ALL | SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3);
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(ctx, TLS1_3_VERSION);
    
    if (SSL_CTX_use_certificate_file(ctx, "certs/server.crt", SSL_FILETYPE_PEM) <= 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Failed to load certificate file: certs/server.crt");
        SSL_CTX_free(ctx);
        return nullptr;
    }

    if (SSL_CTX_use_PrivateKey_file(ctx, "certs/server.key", SSL_FILETYPE_PEM) <= 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Failed to load private key file: certs/server.key");
        SSL_CTX_free(ctx);
        return nullptr;
    }

    if (!SSL_CTX_check_private_key(ctx)) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Private key does not match certificate");
        SSL_CTX_free(ctx);
        return nullptr;
    }

    return ctx;
}

// 前向声明
bool flushSendBuffer(SSL* ssl, Buffer& send_buffer);

bool sslWrite(SSL* ssl, const std::string& data, Buffer& send_buffer) {
    // Add data to send buffer first, then try to flush
    // This avoids lock contention issues
    {
        std::lock_guard<std::mutex> lock(g_tunnel_mutex);
        send_buffer.append(data);
    }
    
    // Flush buffer data
    return flushSendBuffer(ssl, send_buffer);
}

// 新函数：flush 发送缓冲区中的数据
bool flushSendBuffer(SSL* ssl, Buffer& send_buffer) {
    std::string data_to_write;
    {
        std::lock_guard<std::mutex> lock(g_tunnel_mutex);
        if (send_buffer.empty()) return true;
        data_to_write = std::string(send_buffer.c_str(), send_buffer.size());
        send_buffer.clear();
    }
    
    while (!data_to_write.empty()) {
        size_t send_size = (std::min)((size_t)65536, data_to_write.size());
        int ret = SSL_write(ssl, data_to_write.c_str(), (int)send_size);
        if (ret > 0) {
            data_to_write.erase(0, ret);
        } else {
            int err = SSL_get_error(ssl, ret);
            if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
                // SSL 阻塞，将剩余数据保存回 buffer
                std::lock_guard<std::mutex> lock(g_tunnel_mutex);
                send_buffer.append(data_to_write);
                return true;
            } else if (err == SSL_ERROR_SYSCALL) {
                // 检查 errno 来判断是暂时性错误还是致命错误
#ifdef _WIN32
                int sys_err = WSAGetLastError();
                if (sys_err == WSAEWOULDBLOCK || sys_err == WSAEINPROGRESS) {
                    std::lock_guard<std::mutex> lock(g_tunnel_mutex);
                    send_buffer.append(data_to_write);
                    return true;
                }
                LOG_ERROR_FMT_M(MOD_SERVER_SSL, "flushSendBuffer: syscall error (errno=%d), connection broken", sys_err);
#else
                int sys_err = errno;
                if (sys_err == EAGAIN || sys_err == EWOULDBLOCK) {
                    std::lock_guard<std::mutex> lock(g_tunnel_mutex);
                    send_buffer.append(data_to_write);
                    return true;
                }
                LOG_ERROR_FMT_M(MOD_SERVER_SSL, "flushSendBuffer: syscall error (errno=%d), connection broken", sys_err);
#endif
                return false;
            }
            LOG_ERROR_FMT_M(MOD_SERVER_SSL, "flushSendBuffer: SSL_write error (error=%d), failing", err);
            return false;
        }
    }
    
    return true;
}

bool sslRead(SSL* ssl, Buffer& buffer) {
    // 在不持有锁的情况下调用 SSL_read，避免死锁
    char buf[DEFAULT_BUF_SIZE];
    int ret = SSL_read(ssl, buf, sizeof(buf));
    if (ret > 0) {
        std::lock_guard<std::mutex> lock(g_tunnel_mutex);
        buffer.append(buf, ret);
        return true;
    } else if (ret == 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL connection closed by peer");
        return false;
    } else {
        int err = SSL_get_error(ssl, ret);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            return true;
        } else if (err == SSL_ERROR_SYSCALL) {
            // 检查 errno 来判断是暂时性错误还是致命错误
#ifdef _WIN32
            int sys_err = WSAGetLastError();
            if (sys_err == WSAEWOULDBLOCK || sys_err == WSAEINPROGRESS) {
                return true;
            }
            LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL read syscall error (errno=%d), connection broken", sys_err);
#else
            int sys_err = errno;
            if (sys_err == EAGAIN || sys_err == EWOULDBLOCK) {
                return true;
            }
            LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL read syscall error (errno=%d), connection broken", sys_err);
#endif
            return false;
        }
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL read error: error=%d", err);
        return false;
    }
}

bool sendMessage(ClientTunnel* tunnel, uint16_t type, const std::string& payload) {
    uint16_t type_be = htons(type);
    uint32_t len_be = htonl((uint32_t)payload.size());
    
    std::string msg;
    msg.append((const char*)&type_be, 2);
    msg.append((const char*)&len_be, 4);
    msg.append(payload);

    LOG_DEBUG_FMT_M(MOD_SERVER_SSL, "sendMessage: type=%d, payload_size=%zu, msg_size=%zu, tunnel_fd=%d", 
        type, payload.size(), msg.size(), tunnel->fd);
    
    // 检查 tunnel 状态
    if (tunnel->closing || tunnel->pending_delete) {
        LOG_WARN_FMT_M(MOD_SERVER_SSL, "sendMessage: tunnel %d is closing, cannot send", tunnel->fd);
        return false;
    }
    
    bool ret = sslWrite(tunnel->ssl, msg, tunnel->send_buffer);
    
    LOG_DEBUG_FMT_M(MOD_SERVER_SSL, "sendMessage result: ret=%d, send_buffer_size=%zu, tunnel_fd=%d", 
        ret, tunnel->send_buffer.size(), tunnel->fd);
    
    return ret;
}

bool sendAuthAck(ClientTunnel* tunnel, bool success) {
    char result = success ? 1 : 0;
    LOG_INFO_FMT_M(MOD_SERVER_AUTH, "Sending auth ack: success=%d, tunnel_fd=%d", success, tunnel->fd);
    bool ret = sendMessage(tunnel, MSG_AUTH_ACK, std::string(&result, 1));
    LOG_INFO_FMT_M(MOD_SERVER_AUTH, "Auth ack sent: success=%d, ret=%d", success, ret);
    return ret;
}

bool sendHeartbeatAck(ClientTunnel* tunnel) {
    return sendMessage(tunnel, MSG_HEARTBEAT_ACK, "");
}

bool sendConnect(ClientTunnel* tunnel, int conn_id, int public_port) {
    std::string payload;
    uint32_t conn_id_be = htonl((uint32_t)conn_id);
    uint16_t pub_port_be = htons((uint16_t)public_port);
    payload.append((const char*)&conn_id_be, 4);
    payload.append((const char*)&pub_port_be, 2);

    return sendMessage(tunnel, MSG_CONNECT, payload);
}

bool sendData(ClientTunnel* tunnel, int conn_id, const std::string& data) {
    std::string payload;
    uint32_t conn_id_be = htonl((uint32_t)conn_id);
    payload.append((const char*)&conn_id_be, 4);
    payload.append(data);

    return sendMessage(tunnel, MSG_DATA, payload);
}

bool sendClose(ClientTunnel* tunnel, int conn_id) {
    std::string payload;
    uint32_t conn_id_be = htonl((uint32_t)conn_id);
    payload.append((const char*)&conn_id_be, 4);

    return sendMessage(tunnel, MSG_CLOSE, payload);
}

bool sendMappingConfig(ClientTunnel* tunnel, const std::vector<TunnelMapping>& mappings) {
    std::string payload;
    uint16_t count = (uint16_t)mappings.size();
    uint16_t count_be = htons(count);
    payload.append((const char*)&count_be, 2);
    
    for (const auto& m : mappings) {
        uint32_t id_be = htonl((uint32_t)m.mapping_id);
        uint16_t tp_be = htons((uint16_t)m.tunnel_port);
        uint16_t lp_be = htons((uint16_t)m.local_port);
        
        payload.append((const char*)&id_be, 4);
        payload.append((const char*)&tp_be, 2);
        payload.append((const char*)&lp_be, 2);
        
        uint8_t protocol_type = 0;
        if (m.protocol == "http") protocol_type = 1;
        else if (m.protocol == "https") protocol_type = 2;
        payload.append((const char*)&protocol_type, 1);
        
        uint8_t host_len = (uint8_t)m.local_host.length();
        payload.append((const char*)&host_len, 1);
        if (host_len > 0) {
            payload.append(m.local_host);
        }
    }
    
    return sendMessage(tunnel, MSG_MAPPING_CONFIG, payload);
}

void markTunnelClosing(ClientTunnel* tunnel) {
    if (!tunnel || tunnel->closing) return;
    
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Marking tunnel as closing: IP=%s, FD=%d, active_workers=%d, user_conns=%d", 
        tunnel->client_ip.c_str(), tunnel->fd, (int)tunnel->active_workers.load(), (int)tunnel->user_conns.size());
    
    tunnel->closing = true;
    // 注意：不要立即设置 pending_delete = true
    // 应该等待所有 worker 完成后再设置
    // pending_delete 将在 cleanupConnections 中在 active_workers == 0 时设置
    
    // 立即清理非 busy 状态的用户连接
    for (auto it = tunnel->user_conns.begin(); it != tunnel->user_conns.end(); ) {
        UserConnection* uc = *it;
        if (!uc->busy && uc->send_buffer.empty()) {
            // 安全检查：确保 uc 的 tunnel 指向当前 tunnel
            if (uc->tunnel == tunnel) {
                LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Immediately cleaning user connection during tunnel close: conn_id=%d, fd=%d", uc->conn_id, uc->fd);
                FD_CLR(uc->fd, &g_master_read);
                FD_CLR(uc->fd, &g_master_write);
                close_socket(uc->fd);
                g_user_fd_to_conn.erase(uc->fd);
                g_conn_id_to_conn.erase(uc->conn_id);
                delete uc;
                it = tunnel->user_conns.erase(it);
            } else {
                ++it;
            }
        } else {
            // busy 或有数据待发送的连接，标记为 needs_close
            uc->needs_close = true;
            ++it;
        }
    }
    
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Tunnel closing: cleaned non-busy connections, remaining user_conns=%d, active_workers=%d", 
        (int)tunnel->user_conns.size(), (int)tunnel->active_workers.load());
}

void parseConfig(const std::string& filename) {
    g_config.password = DEFAULT_PASSWORD;
    g_config.heartbeat_interval = 3;
    g_config.heartbeat_timeout = 60;  // Increased from 10 to 60 seconds for large file transfers
    g_config.auth_timeout = 5;
    g_config.worker_threads = DEFAULT_WORKER_THREADS;
    g_config.buf_size = DEFAULT_BUF_SIZE;
    g_config.log_config.log_enable = true;
    g_config.log_config.log_level = LogLevel::INFO;
    g_config.log_config.log_path = "./log/";
    g_config.use_token_auth = false;
    g_config.api_server_url = "127.0.0.1";
    g_config.api_server_port = DEFAULT_API_PORT;
    g_config.api_key = "";
    
    FILE* fp = fopen(filename.c_str(), "r");
    if (!fp) {
        return;
    }
    
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = 0;
        
        if (line[0] == '#' || line[0] == '\0') continue;
        
        char* eq_pos = strchr(line, '=');
        if (!eq_pos) continue;
        
        char* key = line;
        while (*key && (*key == ' ' || *key == '\t')) key++;
        
        char* key_end = eq_pos - 1;
        while (key_end >= key && (*key_end == ' ' || *key_end == '\t')) key_end--;
        *(key_end + 1) = '\0';
        
        char* value = eq_pos + 1;
        while (*value && (*value == ' ' || *value == '\t')) value++;
        
        if (strcmp(key, "PASSWORD") == 0) {
            g_config.password = value;
        } else if (strcmp(key, "USE_TOKEN_AUTH") == 0) {
            g_config.use_token_auth = (strcmp(value, "1") == 0 || strcmp(value, "true") == 0);
        } else if (strcmp(key, "API_SERVER_URL") == 0) {
            g_config.api_server_url = value;
        } else if (strcmp(key, "API_SERVER_PORT") == 0) {
            g_config.api_server_port = atoi(value);
        } else if (strcmp(key, "API_KEY") == 0) {
            g_config.api_key = value;
        } else if (strcmp(key, "WORKER_THREADS") == 0) {
            int threads = atoi(value);
            if (threads > 0 && threads <= MAX_WORKER_THREADS) {
                g_config.worker_threads = threads;
            } else if (threads > MAX_WORKER_THREADS) {
                g_config.worker_threads = MAX_WORKER_THREADS;
            }
        } else if (strcmp(key, "BUF_SIZE") == 0) {
            int buf = atoi(value);
            if (buf >= MIN_BUF_SIZE && buf <= MAX_BUF_SIZE) {
                g_config.buf_size = buf;
            } else if (buf < MIN_BUF_SIZE) {
                g_config.buf_size = MIN_BUF_SIZE;
            } else {
                g_config.buf_size = MAX_BUF_SIZE;
            }
        } else if (strcmp(key, "LOG_ENABLE") == 0) {
            g_config.log_config.log_enable = (strcmp(value, "1") == 0 || strcmp(value, "true") == 0);
        } else if (strcmp(key, "LOG_LEVEL") == 0) {
            if (strcmp(value, "DEBUG") == 0) {
                g_config.log_config.log_level = LogLevel::DEBUG;
            } else if (strcmp(value, "INFO") == 0) {
                g_config.log_config.log_level = LogLevel::INFO;
            } else if (strcmp(value, "WARN") == 0) {
                g_config.log_config.log_level = LogLevel::WARN;
            } else if (strcmp(value, "ERROR") == 0) {
                g_config.log_config.log_level = LogLevel::LOG_ERROR;
            }
        } else if (strcmp(key, "LOG_PATH") == 0) {
            g_config.log_config.log_path = value;
            if (g_config.log_config.log_path.back() != '/') {
                g_config.log_config.log_path += '/';
            }
        } else if (strcmp(key, "MAPPING") == 0) {
            int pub_port = atoi(value);
            char* colon = strchr(value, ':');
            if (colon) {
                colon++;
                int loc_port = atoi(colon);
                colon = strchr(colon, ':');
                int timeout = 60;
                if (colon) {
                    timeout = atoi(colon + 1);
                }
                PortMapping m;
                m.public_port = pub_port;
                m.local_port = loc_port;
                m.timeout = timeout;
                m.mapping_id = 0;
                m.local_host = "127.0.0.1";
                m.protocol = "tcp";
                g_config.mappings.push_back(m);
            }
        }
    }
    fclose(fp);
}

int createListenSocket(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to create socket for port %d, errno=%d", port, errno);
        return -1;
    }
    
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
    
    int buf_size = 262144;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, (const char*)&buf_size, sizeof(buf_size));
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (const char*)&buf_size, sizeof(buf_size));
    
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);
    
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to bind to port %d, errno=%d", port, errno);
        close_socket(fd);
        return -1;
    }
    
    if (listen(fd, MAX_CONNECTIONS) < 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to listen on port %d, errno=%d", port, errno);
        close_socket(fd);
        return -1;
    }
    
    setNonBlocking(fd);
    return fd;
}

void handleUserRead(int user_fd) {
    ClientTunnel* tunnel = nullptr;
    UserConnection* uc = nullptr;
    int conn_id = -1;

    // Hold lock while looking up connection to prevent race with cleanup
    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        auto conn_it = g_user_fd_to_conn.find(user_fd);
        if (conn_it == g_user_fd_to_conn.end()) return;
        uc = conn_it->second;
        tunnel = uc->tunnel;
        conn_id = uc->conn_id;
    }

    // Check if connection needs to be closed - skip processing
    if (uc->needs_close) {
        // Already marked for close, skip this read
        return;
    }

    // Check tunnel validity
    if (!tunnel || !uc || uc->busy) {
        if (tunnel == nullptr) {
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "handleUserRead: tunnel is null, cleaning up user_fd=%d, conn_id=%d", 
                user_fd, conn_id);
            FD_CLR(user_fd, &g_master_read);
            FD_CLR(user_fd, &g_master_write);
            close_socket(user_fd);
            {
                std::lock_guard<std::mutex> lock(g_map_mutex);
                g_user_fd_to_conn.erase(user_fd);
                g_conn_id_to_conn.erase(conn_id);
            }
            delete uc;
        }
        return;
    }
    
    // Verify tunnel is still valid
    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        auto tunnel_it = g_tunnels.find(tunnel->fd);
        bool tunnel_valid = (tunnel_it != g_tunnels.end() && tunnel_it->second == tunnel);
    
        if (!tunnel_valid || tunnel->closing || tunnel->pending_delete) {
            if (tunnel->closing || tunnel->pending_delete) {
                LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "handleUserRead: tunnel closing, cleaning up user_fd=%d, conn_id=%d", user_fd, conn_id);
                FD_CLR(user_fd, &g_master_read);
                FD_CLR(user_fd, &g_master_write);
                close_socket(user_fd);
                g_user_fd_to_conn.erase(user_fd);
                g_conn_id_to_conn.erase(conn_id);
                delete uc;
            } else {
                LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "handleUserRead: tunnel not found in map, cleaning up user_fd=%d", user_fd);
                FD_CLR(user_fd, &g_master_read);
                FD_CLR(user_fd, &g_master_write);
                close_socket(user_fd);
                g_user_fd_to_conn.erase(user_fd);
                g_conn_id_to_conn.erase(conn_id);
                delete uc;
            }
            return;
        }
    }

    LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "handleUserRead: user_fd=%d, conn_id=%d, tunnel_fd=%d", 
        user_fd, conn_id, tunnel->fd);

    // Increment active_workers in main thread to prevent race condition
    tunnel->active_workers++;
    uc->busy = true;
    int buf_size = g_config.buf_size;
    int u_fd = uc->fd;
    int tunnel_fd = tunnel->fd;
    
    // Remove fd from read set while busy to prevent CPU spinning
    FD_CLR(user_fd, &g_master_read);
    
    // Re-check tunnel validity after incrementing active_workers
    if (tunnel->closing || tunnel->pending_delete) {
        uc->busy = false;
        tunnel->active_workers--;
        // Re-add to read set since we're not actually processing
        FD_SET(user_fd, &g_master_read);
        LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "handleUserRead: tunnel closing after incrementing active_workers, conn_id=%d", conn_id);
        return;
    }

    g_thread_pool->enqueue([conn_id, buf_size, u_fd, tunnel_fd]() mutable {
        // 检查 tunnel 是否仍然有效（可能在提交后被标记为 closing 或 pending_delete）
        // 通过 g_tunnels 查找 tunnel（使用 tunnel_fd）
        ClientTunnel* current_tunnel = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_map_mutex);
            auto tunnel_it = g_tunnels.find(tunnel_fd);
            if (tunnel_it != g_tunnels.end()) {
                current_tunnel = tunnel_it->second;
            }
        }
        
        // 只检查从g_tunnels中获取的current_tunnel，不再与原始指针比较
        // 原始tunnel指针可能已被释放，访问它是未定义行为
        if (!current_tunnel || current_tunnel->closing || current_tunnel->pending_delete) {
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Lambda aborted: tunnel invalid or closing, conn_id=%d, current=%p", 
                conn_id, (void*)current_tunnel);
            
            // 递减 active_workers
            if (current_tunnel) {
                current_tunnel->active_workers--;
                LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Decremented active_workers for closing tunnel, conn_id=%d", conn_id);
            } else {
                LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Tunnel already deleted, skip active_workers decrement (handled by main thread), conn_id=%d", conn_id);
            }
            
            // 通过 conn_id 查找 uc 并清除 busy 标志
            UserConnection* uc_to_cleanup = nullptr;
            bool needs_close = false;
            {
                std::lock_guard<std::mutex> lock(g_map_mutex);
                auto conn_it = g_conn_id_to_conn.find(conn_id);
                if (conn_it != g_conn_id_to_conn.end()) {
                    uc_to_cleanup = conn_it->second;
                    uc_to_cleanup->busy = false;
                    needs_close = true;
                }
            }
            
            // 如果tunnel已关闭，应该关闭连接
            if (needs_close && uc_to_cleanup) {
                addPendingCloseFd(u_fd);
            } else {
                // 否则重新添加到读集合
                addPendingReadFd(u_fd);
            }
            return;
        }
        
        ClientTunnel* tunnel = current_tunnel;  // 使用从 g_tunnels 中获取的有效指针
        
        std::vector<char> buf(buf_size);
        int total_read = 0;
        bool is_closing = false;
        
        while (true) {
            // 再次检查 tunnel 有效性
            if (tunnel->closing || tunnel->pending_delete) {
                is_closing = true;
                LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Lambda aborted during recv: tunnel closing, conn_id=%d", conn_id);
                break;
            }
            
            int ret = recv(u_fd, buf.data() + total_read, (int)(buf.size() - total_read), 0);
            if (ret <= 0) {
                if (ret == 0 || !wouldBlock()) {
                    is_closing = true;
                }
                break;
            }
            total_read += ret;
            if (total_read >= (int)buf.size()) {
                break;
            }
        }
        
        LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Lambda read completed: conn_id=%d, bytes=%d, is_closing=%d", conn_id, total_read, is_closing);
        
        // 通过 conn_id 查找 uc（而不是使用可能已失效的指针）
        UserConnection* uc = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_map_mutex);
            auto uc_it = g_conn_id_to_conn.find(conn_id);
            if (uc_it == g_conn_id_to_conn.end()) {
                // UserConnection 已被删除
                LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "UserConnection deleted: conn_id=%d", conn_id);
                if (tunnel) tunnel->active_workers--;
                return;
            }
            uc = uc_it->second;
        }
        
        // 检查 uc 的 tunnel 是否与当前 tunnel 匹配
        // 重要：在访问 uc->tunnel 之前，先通过 g_tunnels 查找验证 tunnel 仍然存在
        // 避免访问已释放内存的 uc->tunnel 指针
        {
            std::lock_guard<std::mutex> lock(g_map_mutex);
            auto tunnel_it = g_tunnels.find(tunnel_fd);
            if (tunnel_it == g_tunnels.end() || tunnel_it->second != tunnel) {
                LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Tunnel not found or changed for conn_id=%d", conn_id);
                uc->busy = false;
                if (tunnel) tunnel->active_workers--;
                return;
            }
        }
        
        // 检查 tunnel 是否仍然有效
        if (total_read > 0 && tunnel && !tunnel->closing && !tunnel->pending_delete && tunnel->authenticated) {
            uc->last_active = getTimestamp();
            uint32_t conn_id_be = htonl((uint32_t)conn_id);
            std::string msg;
            uint16_t type_be = htons((uint16_t)MSG_DATA);
            uint32_t len_be = htonl((uint32_t)(4 + total_read));
            msg.append((const char*)&type_be, 2);
            msg.append((const char*)&len_be, 4);
            msg.append((const char*)&conn_id_be, 4);
            msg.append(buf.data(), total_read);
            
            {
                std::lock_guard<std::mutex> lock(g_tunnel_mutex);
                if (!tunnel->closing && !tunnel->pending_delete) {
                    tunnel->send_buffer.append(msg);
                    LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Data forwarded to tunnel: conn_id=%d, bytes=%d, tunnel_fd=%d", conn_id, total_read, tunnel->fd);
                }
            }
            // 添加到待处理写入列表（在锁外执行，避免死锁）
            addPendingWriteFd(tunnel->fd);
        }
        
        // Mark connection as not busy BEFORE any close handling
        // This ensures processPendingCloseFds can see busy=false and clean up properly
        uc->busy = false;
        if (tunnel) tunnel->active_workers--;
        
        if (is_closing) {
            uc->needs_close = true;
            // Now busy=false, so processPendingCloseFds can actually clean up
            addPendingCloseFd(u_fd);
            LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "User connection closing: conn_id=%d, fd=%d", conn_id, u_fd);
        } else {
            // Re-add to read set since we removed it when starting processing
            addPendingReadFd(u_fd);
        }
    });
}

void handleUserWrite(int user_fd) {
    UserConnection* uc = nullptr;
    ClientTunnel* tunnel = nullptr;
    int conn_id = -1;

    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        auto conn_it = g_user_fd_to_conn.find(user_fd);
        if (conn_it == g_user_fd_to_conn.end()) return;
        uc = conn_it->second;
        tunnel = uc->tunnel;
        conn_id = uc->conn_id;
    }

    if (!tunnel || !uc) {
        FD_CLR(user_fd, &g_master_read);
        FD_CLR(user_fd, &g_master_write);
        close_socket(user_fd);
        {
            std::lock_guard<std::mutex> lock(g_map_mutex);
            g_user_fd_to_conn.erase(user_fd);
            g_conn_id_to_conn.erase(conn_id);
        }
        delete uc;
        return;
    }
    
    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        auto tunnel_it = g_tunnels.find(tunnel->fd);
        if (tunnel_it == g_tunnels.end() || tunnel_it->second != tunnel) {
            FD_CLR(user_fd, &g_master_read);
            FD_CLR(user_fd, &g_master_write);
            close_socket(user_fd);
            g_user_fd_to_conn.erase(user_fd);
            g_conn_id_to_conn.erase(conn_id);
            delete uc;
            return;
        }
    }
    
    if (tunnel->closing || tunnel->pending_delete) {
        uc->needs_close = true;
        return;
    }

    // First, move pending_data to send_buffer if available
    if (!uc->pending_data.empty() && uc->send_buffer.empty()) {
        uc->send_buffer.append(uc->pending_data);
        uc->pending_data.clear();
        uc->buffer_full = false;
    }

    if (uc->send_buffer.empty()) {
        removePendingWriteFd(user_fd);
        FD_CLR(user_fd, &g_master_write);
        return;
    }

    int total_sent = 0;
    bool blocked = false;
    
    while (!uc->send_buffer.empty()) {
        size_t chunk_size = (std::min)((size_t)65536, uc->send_buffer.size());
        int ret = send(user_fd, uc->send_buffer.c_str(), (int)chunk_size, 0);
        if (ret > 0) {
            uc->send_buffer.consume(ret);
            uc->last_active = getTimestamp();
            total_sent += ret;
        } else if (ret == 0 || !wouldBlock()) {
            uc->needs_close = true;
            if (total_sent > 0) {
                LOG_DEBUG_FMT_M(MOD_SERVER_FORWARD, "User write closed during send: user_fd=%d, conn_id=%d, sent=%d", user_fd, conn_id, total_sent);
            }
            return;
        } else {
            blocked = true;
            break;
        }
    }

    if (total_sent > 0) {
        LOG_DEBUG_FMT_M(MOD_SERVER_FORWARD, "User write progress: user_fd=%d, conn_id=%d, sent=%d, remaining=%zu", 
            user_fd, conn_id, total_sent, uc->send_buffer.size());
    }

    if (!uc->send_buffer.empty()) {
        // Data still remains in send_buffer (blocked or partial send)
        // Must keep fd in write set so we can retry
        addPendingWriteFd(user_fd);
    } else if (!uc->pending_data.empty()) {
        // send_buffer is empty but pending_data has data waiting
        // Move it to send_buffer and re-add to write set
        uc->send_buffer.append(uc->pending_data);
        uc->pending_data.clear();
        uc->buffer_full = false;
        addPendingWriteFd(user_fd);
    } else {
        // Both buffers are empty - remove from write set
        removePendingWriteFd(user_fd);
        FD_CLR(user_fd, &g_master_write);
    }
}

void handleUserConnection(int user_fd, int public_port) {
    auto pt_it = g_port_to_tunnel.find(public_port);
    if (pt_it == g_port_to_tunnel.end()) {
        LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "No tunnel for public port %d, user_fd=%d (waiting for auth...)", public_port, user_fd);
        
        std::pair<int, int> conn_key = {user_fd, public_port};
        g_pending_conns.push_back(conn_key);
        
        FD_SET(user_fd, &g_master_read);
        if (user_fd > g_max_fd) g_max_fd = user_fd;
        
        return;
    }
    
    int tunnel_fd = pt_it->second;
    ClientTunnel* tunnel = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        auto t_it = g_tunnels.find(tunnel_fd);
        if (t_it == g_tunnels.end()) {
            LOG_ERROR_FMT_M(MOD_SERVER_FORWARD, "Tunnel not found for public port %d, tunnel_fd=%d", public_port, tunnel_fd);
            close_socket(user_fd);
            return;
        }
        tunnel = t_it->second;
    }
    
    if (!tunnel->authenticated) {
        LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Tunnel not authenticated for public port %d, IP=%s, user_fd=%d (waiting for auth...)", public_port, tunnel->client_ip.c_str(), user_fd);
        
        std::pair<int, int> conn_key = {user_fd, public_port};
        g_pending_conns.push_back(conn_key);
        
        FD_SET(user_fd, &g_master_read);
        if (user_fd > g_max_fd) g_max_fd = user_fd;
        
        return;
    }
    
    UserConnection* uc = new UserConnection();
    uc->fd = user_fd;
    uc->conn_id = g_next_conn_id++;
    uc->public_port = public_port;
    uc->last_active = getTimestamp();
    uc->busy = false;
    uc->needs_close = false;
    uc->tunnel = tunnel;
    
    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        tunnel->user_conns.push_back(uc);
        g_user_fd_to_conn[user_fd] = uc;
        g_conn_id_to_conn[uc->conn_id] = uc;
    }

    LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "New user connection: user_fd=%d, conn_id=%d, public_port=%d, tunnel_fd=%d", user_fd, uc->conn_id, public_port, tunnel_fd);

    FD_SET(user_fd, &g_master_read);
    if (user_fd > g_max_fd) g_max_fd = user_fd;

    if (!sendConnect(tunnel, uc->conn_id, public_port)) {
        uc->needs_close = true;
        markTunnelClosing(tunnel);
    }
}

void bindMappingsForTunnel(ClientTunnel* tunnel, const std::vector<TunnelMapping>& mappings) {
    for (const auto& m : mappings) {
        // 检查端口是否已有监听 socket（使用反向映射 O(1) 查找）
        auto port_it = g_port_to_listen_fd.find(m.tunnel_port);
        if (port_it == g_port_to_listen_fd.end()) {
            // 端口还没有监听 socket，需要创建
            int listen_fd = createListenSocket(m.tunnel_port);
            if (listen_fd < 0) {
                LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to create listen socket for port %d (local: %s:%d, proto: %s)", 
                    m.tunnel_port, m.local_host.c_str(), m.local_port, m.protocol.c_str());
                continue;
            }
            g_listen_fd_to_port[listen_fd] = m.tunnel_port;
            g_port_to_listen_fd[m.tunnel_port] = listen_fd;
            FD_SET(listen_fd, &g_master_read);
            if (listen_fd > g_max_fd) g_max_fd = listen_fd;
            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Listening on dynamic port %d, FD=%d (local: %s:%d, proto: %s)", 
                m.tunnel_port, listen_fd, m.local_host.c_str(), m.local_port, m.protocol.c_str());
        } else {
            LOG_DEBUG_FMT_M(MOD_SERVER_MAPPORT, "Port %d already has listen socket (FD=%d), skipping bind", 
                m.tunnel_port, port_it->second);
        }
        
        g_port_to_tunnel[m.tunnel_port] = tunnel->fd;
        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "  Bound tunnel port %d -> tunnel FD %d (local: %s:%d, proto: %s)", 
            m.tunnel_port, tunnel->fd, m.local_host.c_str(), m.local_port, m.protocol.c_str());
    }
}

void processPendingConnections(ClientTunnel* tunnel) {
    for (auto pit = g_pending_conns.begin(); pit != g_pending_conns.end(); ) {
        int user_fd = pit->first;
        int public_port = pit->second;

        auto pt_it = g_port_to_tunnel.find(public_port);
        if (pt_it != g_port_to_tunnel.end() && pt_it->second == tunnel->fd) {
            UserConnection* uc = new UserConnection();
            uc->fd = user_fd;
            uc->conn_id = g_next_conn_id++;
            uc->public_port = public_port;
            uc->last_active = getTimestamp();
            uc->busy = false;
            uc->needs_close = false;
            uc->tunnel = tunnel;
            tunnel->user_conns.push_back(uc);
            g_user_fd_to_conn[user_fd] = uc;
            g_conn_id_to_conn[uc->conn_id] = uc;

            LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "New user connection: user_fd=%d, conn_id=%d, public_port=%d, tunnel_fd=%d", user_fd, uc->conn_id, public_port, tunnel->fd);

            FD_SET(user_fd, &g_master_read);
            if (user_fd > g_max_fd) g_max_fd = user_fd;

            if (!sendConnect(tunnel, uc->conn_id, public_port)) {
                uc->needs_close = true;
                markTunnelClosing(tunnel);
            }

            pit = g_pending_conns.erase(pit);
        } else {
            ++pit;
        }
    }
}

void handleTunnelData(int fd) {
    ClientTunnel* tunnel = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        auto it = g_tunnels.find(fd);
        if (it == g_tunnels.end()) return;
        tunnel = it->second;
    }
    
    // 检查 tunnel 是否正在关闭
    if (tunnel->closing || tunnel->pending_delete) {
        return;
    }

    // 记录读取前的 buffer 大小，用于检测是否有新数据
    size_t prev_buffer_size = tunnel->recv_buffer.size();
    
    if (!sslRead(tunnel->ssl, tunnel->recv_buffer)) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Failed to read from tunnel: fd=%d, IP=%s", fd, tunnel->client_ip.c_str());
        markTunnelClosing(tunnel);
        return;
    }

    // 如果读取后 buffer 没有增长，说明没有新数据（可能是暂时性错误），直接返回
    if (tunnel->recv_buffer.size() == prev_buffer_size && prev_buffer_size < 6) {
        return;
    }

    while (tunnel->recv_buffer.size() >= 6) {
        // 再次检查 tunnel 状态，防止在处理过程中被关闭
        if (tunnel->closing || tunnel->pending_delete) {
            break;
        }
        
        uint16_t type = ntohs(*(uint16_t*)tunnel->recv_buffer.c_str());
        uint32_t len = ntohl(*(uint32_t*)(tunnel->recv_buffer.c_str() + 2));

        if (tunnel->recv_buffer.size() < 6 + len) {
            break;
        }

        // 安全检查：防止恶意或错误的长度值
        if (len > MAX_BUF_SIZE) {
            LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Invalid message length: %u bytes, max allowed: %d", len, MAX_BUF_SIZE);
            markTunnelClosing(tunnel);
            break;
        }

        std::string payload = tunnel->recv_buffer.substr(6, len);
        tunnel->recv_buffer.consume(6 + len);
        tunnel->last_active = getTimestamp();

        switch (type) {
            case MSG_AUTH: {
                if (g_config.use_token_auth) {
                    if (g_config.api_key.empty()) {
                        LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "API key not configured for token auth");
                        sendAuthAck(tunnel, false);
                        markTunnelClosing(tunnel);
                        return;
                    }
                    
                    TokenVerifyResult result;
                    if (verifyTokenViaAPI(payload, result)) {
                        if (result.valid) {
                            tunnel->authenticated = true;
                            tunnel->tunnel_mappings = result.mappings;
                            g_tunnel_mappings[tunnel->fd] = result.mappings;
                            
                            LOG_INFO_FMT_M(MOD_SERVER_AUTH, "Client authenticated via Token: user=%s, IP=%s, FD=%d", 
                                result.username.c_str(), tunnel->client_ip.c_str(), tunnel->fd);
                            
                            if (!result.mappings.empty()) {
                                LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Binding %d port mappings for tunnel: FD=%d", 
                                    (int)result.mappings.size(), tunnel->fd);
                                bindMappingsForTunnel(tunnel, result.mappings);
                                
                                if (!sendMappingConfig(tunnel, result.mappings)) {
                                    LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to send mapping config to client");
                                } else {
                                    LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Mapping config sent to client: IP=%s", tunnel->client_ip.c_str());
                                }
                            }
                            
                            processPendingConnections(tunnel);
                            
                            if (!sendAuthAck(tunnel, true)) {
                                markTunnelClosing(tunnel);
                                return;
                            }
                        } else {
                            LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Token verification failed: %s, IP=%s, FD=%d", 
                                result.message.c_str(), tunnel->client_ip.c_str(), tunnel->fd);
                            sendAuthAck(tunnel, false);
                            markTunnelClosing(tunnel);
                            return;
                        }
                    } else {
                        LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "API call failed for token verification, IP=%s, FD=%d", tunnel->client_ip.c_str(), tunnel->fd);
                        sendAuthAck(tunnel, false);
                        markTunnelClosing(tunnel);
                        return;
                    }
                } else {
                    LOG_DEBUG_FMT_M(MOD_SERVER_AUTH, "Password auth branch entered: payload_len=%zu, expected_pwd_len=%zu, mappings_size=%zu", 
                        payload.size(), g_config.password.size(), g_config.mappings.size());
                    if (payload == g_config.password) {
                        tunnel->authenticated = true;
                        LOG_INFO_FMT_M(MOD_SERVER_AUTH, "Client authenticated: IP=%s, FD=%d", tunnel->client_ip.c_str(), tunnel->fd);

                        // 从 g_config.mappings 创建 TunnelMapping 列表
                        std::vector<TunnelMapping> tunnel_mappings;
                        int mapping_id = 0;
                        for (const auto& m : g_config.mappings) {
                            TunnelMapping tm;
                            tm.mapping_id = mapping_id++;
                            tm.tunnel_port = m.public_port;
                            tm.local_port = m.local_port;
                            tm.local_host = m.local_host;
                            tm.protocol = m.protocol;
                            tunnel_mappings.push_back(tm);
                            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Added mapping: id=%d, tunnel_port=%d, local_port=%d, host=%s, proto=%s",
                                tm.mapping_id, tm.tunnel_port, tm.local_port, tm.local_host.c_str(), tm.protocol.c_str());
                        }
                        
                        // 存储映射到 tunnel
                        tunnel->tunnel_mappings = tunnel_mappings;
                        g_tunnel_mappings[tunnel->fd] = tunnel_mappings;
                        
                        // 绑定端口映射
                        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Binding %zu port mappings for tunnel: FD=%d", 
                            tunnel_mappings.size(), tunnel->fd);
                        bindMappingsForTunnel(tunnel, tunnel_mappings);
                        
                        // 发送映射配置给客户端
                        if (!tunnel_mappings.empty()) {
                            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Sending mapping config to client: count=%zu", tunnel_mappings.size());
                            if (!sendMappingConfig(tunnel, tunnel_mappings)) {
                                LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to send mapping config to client");
                            } else {
                                LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Mapping config sent to client: IP=%s", tunnel->client_ip.c_str());
                            }
                        } else {
                            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "No mappings to send to client");
                        }

                        processPendingConnections(tunnel);

                        if (!sendAuthAck(tunnel, true)) {
                            markTunnelClosing(tunnel);
                            return;
                        }
                    } else {
                        LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Authentication failed: IP=%s, FD=%d, password mismatch", tunnel->client_ip.c_str(), tunnel->fd);
                        sendAuthAck(tunnel, false);
                        markTunnelClosing(tunnel);
                        return;
                    }
                }
                break;
            }
            case MSG_HEARTBEAT:
                sendHeartbeatAck(tunnel);
                tunnel->last_heartbeat = getTimestamp();
                LOG_DEBUG_FMT_M(MOD_SERVER_HEARTBEAT, "Received heartbeat from client: IP=%s, FD=%d", tunnel->client_ip.c_str(), tunnel->fd);
                break;
            case MSG_CONNECT: {
                uint16_t public_port = ntohs(*(uint16_t*)payload.c_str());
                LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Client connect request: public_port=%d, tunnel_fd=%d", public_port, tunnel->fd);
                break;
            }
            case MSG_CONNECT_ACK: {
                if (payload.size() < 5) break;
                bool success = (unsigned char)payload[0] == 1;
                uint32_t conn_id = ntohl(*(uint32_t*)(payload.c_str() + 1));
                LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Connect ack: conn_id=%d, success=%s, tunnel_fd=%d", conn_id, success ? "true" : "false", tunnel->fd);
                break;
            }
            case MSG_DATA: {
                if (payload.size() < 4) break;
                uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
                std::string data = payload.substr(4);

                UserConnection* uc = nullptr;
                {
                    std::lock_guard<std::mutex> lock(g_map_mutex);
                    auto conn_it = g_conn_id_to_conn.find(conn_id);
                    if (conn_it != g_conn_id_to_conn.end()) {
                        uc = conn_it->second;
                    }
                }
                
                if (uc) {
                    // 通过 g_tunnels 查找验证 tunnel 的有效性，避免访问 uc->tunnel 悬垂指针
                    bool tunnel_valid = false;
                    {
                        std::lock_guard<std::mutex> lock(g_map_mutex);
                        auto tunnel_it = g_tunnels.find(tunnel->fd);
                        if (tunnel_it != g_tunnels.end() && tunnel_it->second == tunnel) {
                            tunnel_valid = true;
                        }
                    }
                    
                    if (tunnel_valid && !tunnel->closing && !tunnel->pending_delete) {
                        // Check send_buffer size to prevent memory overflow
                        // Increased limit to 256MB to support large file transfers
                        const size_t MAX_SEND_BUFFER = MAX_BUF_SIZE * 256;
                        if (uc->send_buffer.size() + data.size() > MAX_SEND_BUFFER) {
                            // Per-connection flow control: store data in pending buffer
                            // Do NOT stop reading from tunnel - other connections should still work
                            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Send buffer approaching limit: conn_id=%d, current=%zu, incoming=%zu, max=%zu", 
                                conn_id, uc->send_buffer.size(), data.size(), MAX_SEND_BUFFER);
                            
                            // Save the data in a pending buffer for this specific connection
                            // Other connections are not affected
                            uc->pending_data.append(data);
                            uc->buffer_full = true;
                            // Add user fd to write set so handleUserWrite will be called
                            // to process pending_data when send_buffer is drained
                            addPendingWriteFd(uc->fd);
                            // Don't break - continue processing other connections' data
                            // Just skip this connection's data for now
                            continue;
                        }
                        
                        // Process pending data first (from previous overflow)
                        if (!uc->pending_data.empty()) {
                            uc->send_buffer.append(uc->pending_data);
                            uc->pending_data.clear();
                            uc->buffer_full = false;
                        }
                        
                        uc->send_buffer.append(data);
                        uc->last_active = getTimestamp();
                        // 安全地添加到写入集合（使用待处理写入 fd 机制）
                        addPendingWriteFd(uc->fd);
                        LOG_DEBUG_FMT_M(MOD_SERVER_FORWARD, "Data received from client: conn_id=%d, bytes=%zu, user_fd=%d, buffer_size=%zu", 
                            conn_id, data.size(), uc->fd, uc->send_buffer.size());
                    } else {
                        LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Data dropped: conn_id=%d, tunnel invalid or closing", 
                            conn_id);
                    }
                } else {
                    LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Data received for unknown conn_id=%d", conn_id);
                }
                break;
            }
            case MSG_CLOSE: {
                if (payload.size() < 4) break;
                uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());

                UserConnection* uc = nullptr;
                {
                    std::lock_guard<std::mutex> lock(g_map_mutex);
                    auto conn_it = g_conn_id_to_conn.find(conn_id);
                    if (conn_it != g_conn_id_to_conn.end()) {
                        uc = conn_it->second;
                    }
                }
                
                if (uc) {
                    // 通过 g_tunnels 查找验证 tunnel 的有效性
                    bool tunnel_valid = false;
                    {
                        std::lock_guard<std::mutex> lock(g_map_mutex);
                        auto tunnel_it = g_tunnels.find(tunnel->fd);
                        if (tunnel_it != g_tunnels.end() && tunnel_it->second == tunnel) {
                            tunnel_valid = true;
                        }
                    }
                    
                    if (tunnel_valid) {
                        uc->needs_close = true;
                        LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Client requested close: conn_id=%d, user_fd=%d", conn_id, uc->fd);
                    } else {
                        LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "MSG_CLOSE rejected: conn_id=%d, tunnel invalid", conn_id);
                    }
                } else {
                    LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "MSG_CLOSE rejected: conn_id=%d, unknown conn", conn_id);
                }
                break;
            }
        }
    }
    
    // 检查是否有数据待发送，如果有则添加 fd 到待处理写入列表
    if (!tunnel->send_buffer.empty()) {
        LOG_DEBUG_FMT_M(MOD_SERVER_SSL, "Tunnel %d has data to send (%zu bytes), adding to pending write list", fd, tunnel->send_buffer.size());
        addPendingWriteFd(fd);
    }
}

void handleTunnelWrite(int fd) {
    ClientTunnel* tunnel = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_map_mutex);
        auto it = g_tunnels.find(fd);
        if (it == g_tunnels.end()) return;
        tunnel = it->second;
    }

    if (!tunnel) return;
    
    if (tunnel->send_buffer.empty()) {
        removePendingWriteFd(fd);
        FD_CLR(fd, &g_master_write);
        return;
    }
    
    if (tunnel->closing || tunnel->pending_delete) {
        return;
    }

    bool result = flushSendBuffer(tunnel->ssl, tunnel->send_buffer);
    
    if (!result) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "flushSendBuffer failed for fd=%d, marking tunnel as closing", fd);
        markTunnelClosing(tunnel);
        return;
    }
    
    if (tunnel->send_buffer.empty()) {
        removePendingWriteFd(fd);
        FD_CLR(fd, &g_master_write);
    } else {
        // Critical fix: when flushSendBuffer returns true but buffer still has data,
        // it means the socket is temporarily unavailable (EAGAIN/WANT_WRITE).
        // We MUST re-add fd to pending_write_fds so that select will wake up 
        // when the socket becomes writable again.
        // Without this, the fd stays in g_master_write but send always returns EAGAIN,
        // causing an infinite busy loop that starves all other connections.
        addPendingWriteFd(fd);
    }
}

void cleanupConnections() {
    uint64_t now = getTimestamp();
    
    for (auto it = g_tunnels.begin(); it != g_tunnels.end(); ++it) {
        ClientTunnel* tunnel = it->second;
        int fd = tunnel->fd;

        if (!tunnel->closing) {
            if (!tunnel->authenticated && tunnel->ssl_connected &&
                (uint64_t)(now - tunnel->connect_time) > (uint64_t)g_config.auth_timeout) {
                LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Authentication timeout: IP=%s, FD=%d, timeout=%ds", tunnel->client_ip.c_str(), fd, g_config.auth_timeout);
                markTunnelClosing(tunnel);
            }
            if (tunnel->authenticated &&
                (uint64_t)(now - tunnel->last_heartbeat) > (uint64_t)g_config.heartbeat_timeout) {
                LOG_ERROR_FMT_M(MOD_SERVER_HEARTBEAT, "Heartbeat timeout: IP=%s, FD=%d, last_heartbeat=%lu, timeout=%ds", tunnel->client_ip.c_str(), fd, (unsigned long)tunnel->last_heartbeat, g_config.heartbeat_timeout);
                markTunnelClosing(tunnel);
            }
        }

        if (tunnel->closing) {
            // 标记所有剩余的用户连接需要关闭
            // 同时强制清理 busy 状态的连接，确保 active_workers 能及时归零
            for (auto uc_it = tunnel->user_conns.begin(); uc_it != tunnel->user_conns.end(); ) {
                UserConnection* uc = *uc_it;
                uc->needs_close = true;
                
                if (uc->busy) {
                    // 强制清理 busy 连接，先清除 busy 标志
                    LOG_WARN_FMT_M(MOD_SERVER_MAIN, "Force cleaning busy user connection during cleanup: conn_id=%d, fd=%d", uc->conn_id, uc->fd);
                    uc->busy = false;
                    if (tunnel->active_workers > 0) {
                        tunnel->active_workers--;
                    }
                    FD_CLR(uc->fd, &g_master_read);
                    FD_CLR(uc->fd, &g_master_write);
                    close_socket(uc->fd);
                    g_user_fd_to_conn.erase(uc->fd);
                    g_conn_id_to_conn.erase(uc->conn_id);
                    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Forced cleaned busy connection: conn_id=%d, fd=%d", uc->conn_id, uc->fd);
                    delete uc;
                    uc_it = tunnel->user_conns.erase(uc_it);
                } else {
                    ++uc_it;
                }
            }
            
            // 当 tunnel 正在关闭且所有 worker 已完成时，标记为待删除
            if (!tunnel->pending_delete && tunnel->active_workers == 0) {
                LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Tunnel ready for deletion: IP=%s, FD=%d, active_workers=%d", 
                    tunnel->client_ip.c_str(), fd, (int)tunnel->active_workers.load());
                tunnel->pending_delete = true;
            }
        }

        // 处理非 closing 状态的用户连接超时
        if (!tunnel->closing) {
            for (auto uc_it = tunnel->user_conns.begin(); uc_it != tunnel->user_conns.end(); ) {
                UserConnection* uc = *uc_it;
                bool mapping_found = false;
                
                if (g_config.use_token_auth) {
                    auto tm_it = g_tunnel_mappings.find(fd);
                    if (tm_it != g_tunnel_mappings.end()) {
                        for (const auto& m : tm_it->second) {
                            if (m.tunnel_port == uc->public_port) {
                                uint64_t timeout = 60;
                                if (m.protocol == "http" || m.protocol == "https") {
                                    timeout = 60;
                                } else {
                                    timeout = 300;
                                }
                                if (now - uc->last_active > timeout) {
                                    uc->needs_close = true;
                                }
                                mapping_found = true;
                                break;
                            }
                        }
                    }
                    if (!mapping_found) {
                        uc->needs_close = true;
                    }
                } else {
                    for (const auto& m : g_config.mappings) {
                        if (m.public_port == uc->public_port &&
                            (uint64_t)(now - uc->last_active) > (uint64_t)m.timeout) {
                            uc->needs_close = true;
                            break;
                        }
                    }
                }
                ++uc_it;
            }
        }
    }

    // 第二阶段：处理需要关闭的用户连接
    for (auto it = g_tunnels.begin(); it != g_tunnels.end(); ) {
        ClientTunnel* tunnel = it->second;

        for (auto uc_it = tunnel->user_conns.begin(); uc_it != tunnel->user_conns.end(); ) {
            UserConnection* uc = *uc_it;

            if (uc->needs_close && !uc->busy && uc->send_buffer.empty()) {
                // 安全检查：确保 uc 的 tunnel 指向当前 tunnel
                if (uc->tunnel != tunnel) {
                    ++uc_it;
                    continue;
                }
                
                FD_CLR(uc->fd, &g_master_read);
                FD_CLR(uc->fd, &g_master_write);
                close_socket(uc->fd);
                g_user_fd_to_conn.erase(uc->fd);
                g_conn_id_to_conn.erase(uc->conn_id);

                if (!tunnel->closing && tunnel->authenticated) {
                    sendClose(tunnel, uc->conn_id);
                }

                LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "User connection closed: conn_id=%d, fd=%d", uc->conn_id, uc->fd);
                delete uc;
                uc_it = tunnel->user_conns.erase(uc_it);
            } else if (tunnel->closing && uc->busy) {
                // 当 tunnel 已关闭且用户连接处于 busy 状态时，强制清理
                // 因为 handleUserRead 中已经不再为 closing 的 tunnel 提交新任务
                // 所以这些 busy 连接的 lambda 任务应该已经完成或即将完成
                LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Force cleaning busy user connection for closing tunnel: conn_id=%d, fd=%d", uc->conn_id, uc->fd);
                
                // 先清除 busy 标志，然后递减 active_workers
                // 这是安全的，因为 lambda 函数在检测到 tunnel closing 时会退出
                uc->busy = false;
                if (tunnel->active_workers > 0) {
                    tunnel->active_workers--;
                }
                
                FD_CLR(uc->fd, &g_master_read);
                FD_CLR(uc->fd, &g_master_write);
                close_socket(uc->fd);
                g_user_fd_to_conn.erase(uc->fd);
                g_conn_id_to_conn.erase(uc->conn_id);
                LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Forced cleaned busy user connection: conn_id=%d, fd=%d", uc->conn_id, uc->fd);
                delete uc;
                uc_it = tunnel->user_conns.erase(uc_it);
            } else {
                ++uc_it;
            }
        }

        ++it;
    }

    // 第三阶段：删除 pending_delete 且没有活跃 worker 的 tunnel
    for (auto it = g_tunnels.begin(); it != g_tunnels.end(); ) {
        ClientTunnel* tunnel = it->second;
        int fd = tunnel->fd;

        if (!tunnel->pending_delete || tunnel->active_workers != 0) {
            ++it;
            continue;
        }

        // 清理剩余的用户连接（等待非 busy 状态）
        bool has_busy_connections = false;
        for (auto uc_it = tunnel->user_conns.begin(); uc_it != tunnel->user_conns.end(); ) {
            UserConnection* uc = *uc_it;
            if (uc->busy) {
                has_busy_connections = true;
                ++uc_it;
                continue;
            }
            
            // 强制关闭非 busy 的连接
            FD_CLR(uc->fd, &g_master_read);
            FD_CLR(uc->fd, &g_master_write);
            close_socket(uc->fd);
            g_user_fd_to_conn.erase(uc->fd);
            g_conn_id_to_conn.erase(uc->conn_id);
            LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Deleting user connection during tunnel close: conn_id=%d, fd=%d", 
                uc->conn_id, uc->fd);
            delete uc;
            uc_it = tunnel->user_conns.erase(uc_it);
        }

        // 如果还有 busy 连接，不能删除 tunnel
        if (has_busy_connections) {
            ++it;
            continue;
        }

        // 清理端口映射
        if (g_config.use_token_auth) {
            auto tm_it = g_tunnel_mappings.find(fd);
            if (tm_it != g_tunnel_mappings.end()) {
                std::vector<int> listen_fds_to_close;
                std::vector<int> ports_to_erase;
                
                for (const auto& m : tm_it->second) {
                    auto pt_it = g_port_to_tunnel.find(m.tunnel_port);
                    if (pt_it != g_port_to_tunnel.end() && pt_it->second == fd) {
                        // 检查该端口是否还有其他 tunnel 在使用
                        bool port_used_by_other = false;
                        for (const auto& other_it : g_port_to_tunnel) {
                            if (other_it.first == m.tunnel_port && other_it.second != fd) {
                                port_used_by_other = true;
                                break;
                            }
                        }
                        
                        if (!port_used_by_other) {
                            for (auto lf_it = g_listen_fd_to_port.begin(); lf_it != g_listen_fd_to_port.end(); ++lf_it) {
                                if (lf_it->second == m.tunnel_port) {
                                    listen_fds_to_close.push_back(lf_it->first);
                                    break;
                                }
                            }
                        }
                        ports_to_erase.push_back(m.tunnel_port);
                    }
                }
                
                for (int port : ports_to_erase) {
                    g_port_to_tunnel.erase(port);
                }
                
                g_tunnel_mappings.erase(tm_it);
                
                for (int listen_fd : listen_fds_to_close) {
                    auto lf_it = g_listen_fd_to_port.find(listen_fd);
                    if (lf_it != g_listen_fd_to_port.end()) {
                        int port = lf_it->second;
                        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Closing dynamic listen socket for port %d, FD=%d", port, listen_fd);
                        FD_CLR(listen_fd, &g_master_read);
                        FD_CLR(listen_fd, &g_master_write);
                        close_socket(listen_fd);
                        g_port_to_listen_fd.erase(port);
                        g_listen_fd_to_port.erase(lf_it);
                    }
                }
            }
        } else {
            for (const auto& m : g_config.mappings) {
                auto pt_it = g_port_to_tunnel.find(m.public_port);
                if (pt_it != g_port_to_tunnel.end() && pt_it->second == fd) {
                    g_port_to_tunnel.erase(pt_it);
                }
            }
        }

        // 清理 pending connections
        for (auto pit = g_pending_conns.begin(); pit != g_pending_conns.end(); ) {
            auto pt_it = g_port_to_tunnel.find(pit->second);
            if (pt_it == g_port_to_tunnel.end()) {
                FD_CLR(pit->first, &g_master_read);
                close_socket(pit->first);
                pit = g_pending_conns.erase(pit);
            } else {
                ++pit;
            }
        }

        // 记录删除日志
        LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Tunnel closing: IP=%s, FD=%d, active_workers=%d, user_conns=%d", 
            tunnel->client_ip.c_str(), fd, (int)tunnel->active_workers.load(), (int)tunnel->user_conns.size());

        // 在删除前保存 client_ip
        std::string saved_ip = tunnel->client_ip;

        // 安全释放资源
        if (tunnel->ssl) {
            SSL_shutdown(tunnel->ssl);
            SSL_free(tunnel->ssl);
            tunnel->ssl = nullptr;
        }
        FD_CLR(fd, &g_master_read);
        FD_CLR(fd, &g_master_write);
        close_socket(fd);
        
        // 从映射表中移除
        g_tunnels.erase(it);
        
        // 删除 tunnel 对象
        delete tunnel;
        tunnel = nullptr;

        LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Tunnel closed: IP=%s, FD=%d", saved_ip.c_str(), fd);
        
        it = g_tunnels.begin();
        continue;
    }
}

void crashHandler(int sig_num) {
    LOG_ERROR_FMT_M(MOD_SERVER_MAIN, "CRASH! Signal %d received. Stack trace:", sig_num);
    
    // 打印堆栈信息
#ifdef _WIN32
    // Windows 下可以使用 StackWalk 等 API
    LOG_ERROR_FMT_M(MOD_SERVER_MAIN, "Stack trace not available on Windows");
#else
    void* array[50];
    int size = backtrace(array, 50);
    char** strings = backtrace_symbols(array, size);
    for (int i = 0; i < size; i++) {
        LOG_ERROR_FMT_M(MOD_SERVER_MAIN, "  [%d] %s", i, strings[i]);
    }
    if (strings) free(strings);
#endif
    
    // 清理资源
    if (g_logger) {
        g_logger->error(MOD_SERVER_MAIN, "Server crashed, cleaning up...");
        g_logger->close();
    }
    
    // 恢复默认信号处理并重新触发（使用全局作用域的 signal 函数）
    std::signal(sig_num, SIG_DFL);
    std::raise(sig_num);
}

int main(int argc, char* argv[]) {
    // Register crash signal handlers
    signal(SIGSEGV, crashHandler);
    signal(SIGABRT, crashHandler);
#ifndef _WIN32
    signal(SIGBUS, crashHandler);
    signal(SIGILL, crashHandler);
    signal(SIGFPE, crashHandler);
#endif
    
#ifdef _WIN32
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);
#endif

    std::string config_file = "config.ini";
    if (argc > 1) {
        config_file = argv[1];
    }
    
    parseConfig(config_file);
    
    g_logger = new Logger("Server");
    g_logger->init(g_config.log_config);
    
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "ChireNat Server starting...");
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Config loaded, log_enable=%d, log_level=%d", g_config.log_config.log_enable, (int)g_config.log_config.log_level);
    
    if (g_config.use_token_auth) {
        LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Token authentication enabled");
        LOG_INFO_FMT_M(MOD_SERVER_MAIN, "API server: %s:%d", g_config.api_server_url.c_str(), g_config.api_server_port);
        if (g_config.api_key.empty()) {
            LOG_WARN_FMT_M(MOD_SERVER_MAIN, "API key not configured! Token auth will fail. Set API_KEY in config.ini");
        } else {
            LOG_INFO_FMT_M(MOD_SERVER_MAIN, "API key configured: %s...%s", 
                g_config.api_key.substr(0, 4).c_str(), 
                g_config.api_key.length() > 4 ? g_config.api_key.substr(g_config.api_key.length() - 4).c_str() : "");
        }
    } else {
        LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Password authentication enabled");
        LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Password: %s", g_config.password.c_str());
        
        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Loading port mapping rules:");
        for (const auto& m : g_config.mappings) {
            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "  Public %d -> Local %d (timeout=%ds)", m.public_port, m.local_port, m.timeout);
        }
    }
    
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Worker threads: %d", g_config.worker_threads);
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Buffer size: %d bytes", g_config.buf_size);
    
    g_thread_pool = new ThreadPool(g_config.worker_threads);
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Thread pool created with %d workers", g_config.worker_threads);
    
    LOG_INFO_FMT_M(MOD_SERVER_SSL, "Initializing SSL context...");
    initSSL();
    SSL_CTX* ssl_ctx = createSSLContext();
    if (!ssl_ctx) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Failed to create SSL context, system error");
        return 1;
    }
    LOG_INFO_FMT_M(MOD_SERVER_SSL, "SSL global context initialized successfully");
    
    int ctrl_fd = createListenSocket(CTRL_PORT);
    if (ctrl_fd < 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_MAIN, "Failed to create control port listen socket on %d, port may be in use or permission denied", CTRL_PORT);
        SSL_CTX_free(ssl_ctx);
        return 1;
    }
    
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Control port listening on %d, FD=%d", CTRL_PORT, ctrl_fd);
    
    FD_ZERO(&g_master_read);
    FD_ZERO(&g_master_write);
    FD_SET(ctrl_fd, &g_master_read);
    g_max_fd = ctrl_fd;
    
    if (!g_config.use_token_auth) {
        for (const auto& m : g_config.mappings) {
            int fd = createListenSocket(m.public_port);
            if (fd < 0) {
                LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to create listen socket for port %d, port may be in use or permission denied", m.public_port);
                continue;
            }
            g_listen_fd_to_port[fd] = m.public_port;
            g_port_to_listen_fd[m.public_port] = fd;
            FD_SET(fd, &g_master_read);
            if (fd > g_max_fd) g_max_fd = fd;
            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Listening on public port %d, FD=%d", m.public_port, fd);
        }
    } else {
        LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Token auth mode: public ports will be dynamically allocated from API mappings");
    }
    
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "ChireNat Server started successfully, max_fd=%d", g_max_fd);
    
    while (true) {
        // 处理待处理的写入 fd（从工作线程添加的）
        processPendingWriteFds();
        // 处理待关闭的 fd（从工作线程添加的），防止select持续返回导致无限循环
        processPendingCloseFds();
        // 处理待重新加入读取集合的fd
        processPendingReadFds();
        
        fd_set read_fds = g_master_read;
        fd_set write_fds = g_master_write;
        
        // 动态调整超时时间：使用更快的响应策略
        bool has_active_writes = false;
        bool has_active_reads = false;
        for (int i = 0; i <= g_max_fd; i++) {
            if (FD_ISSET(i, &g_master_write)) {
                has_active_writes = true;
            }
            if (FD_ISSET(i, &g_master_read)) {
                has_active_reads = true;
            }
        }
        
        bool has_pending_writes = false;
        bool has_pending_closes = false;
        bool has_pending_reads = false;
        {
            std::lock_guard<std::mutex> lock(g_pending_write_mutex);
            has_pending_writes = !g_pending_write_fds.empty();
        }
        {
            std::lock_guard<std::mutex> lock(g_pending_close_mutex);
            has_pending_closes = !g_pending_close_fds.empty();
        }
        {
            std::lock_guard<std::mutex> lock(g_pending_read_mutex);
            has_pending_reads = !g_pending_read_fds.empty();
        }
        
        struct timeval timeout;
        if (has_active_writes || has_pending_writes || has_pending_reads || has_pending_closes) {
            // 有活跃操作或待处理事件时，使用10ms超时以快速响应
            timeout.tv_sec = 0;
            timeout.tv_usec = 10000;
        } else if (has_active_reads) {
            // 只有读操作时，使用50ms超时
            timeout.tv_sec = 0;
            timeout.tv_usec = 50000;
        } else {
            // 完全空闲时使用较长超时，减少CPU占用
            timeout.tv_sec = 1;
            timeout.tv_usec = 0;
        }
        
        int ret = select(g_max_fd + 1, &read_fds, &write_fds, nullptr, &timeout);
        if (ret < 0) {
            LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "Select error, errno=%d", errno);
            break;
        }
        
        if (ret == 0) {
            cleanupConnections();
            continue;
        }
        
        for (int fd = 0; fd <= g_max_fd; ++fd) {
            if (FD_ISSET(fd, &read_fds)) {
                if (fd == ctrl_fd) {
                    struct sockaddr_in client_addr;
                    socklen_t addr_len = sizeof(client_addr);
                    int client_fd = accept(fd, (struct sockaddr*)&client_addr, &addr_len);
                    if (client_fd < 0) {
                        if (!wouldBlock()) {
                            LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "Accept error for control port, errno=%d", errno);
                        }
                        continue;
                    }
                    
                    setNonBlocking(client_fd);
                    
                    ClientTunnel* tunnel = new ClientTunnel();
                    tunnel->fd = client_fd;
                    tunnel->ssl = SSL_new(ssl_ctx);
                    SSL_set_fd(tunnel->ssl, client_fd);
                    tunnel->client_ip = inet_ntoa(client_addr.sin_addr);
                    tunnel->authenticated = false;
                    tunnel->connect_time = getTimestamp();
                    tunnel->ssl_connected = false;
                    tunnel->last_heartbeat = getTimestamp();
                    tunnel->last_active = getTimestamp();
                    tunnel->closing = false;
                    tunnel->pending_delete = false;
                    tunnel->active_workers = 0;
                    tunnel->tunnel_mappings.clear();
                    tunnel->user_conns.clear();
                    
                    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Creating new tunnel: IP=%s, FD=%d, tunnel_ptr=%p", 
                        tunnel->client_ip.c_str(), client_fd, tunnel);
                    
                    g_tunnels[client_fd] = tunnel;
                    
                    FD_SET(client_fd, &g_master_read);
                    if (client_fd > g_max_fd) g_max_fd = client_fd;
                    
                    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "New client tunnel connection: IP=%s, FD=%d", tunnel->client_ip.c_str(), client_fd);
                } else {
                    auto port_it = g_listen_fd_to_port.find(fd);
                    if (port_it != g_listen_fd_to_port.end()) {
                        struct sockaddr_in client_addr;
                        socklen_t addr_len = sizeof(client_addr);
                        int user_fd = accept(fd, (struct sockaddr*)&client_addr, &addr_len);
                        if (user_fd < 0) {
                            if (!wouldBlock()) {
                                LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "Accept error for port %d, errno=%d", port_it->second, errno);
                            }
                            continue;
                        }
                        
                        setNonBlocking(user_fd);
                        handleUserConnection(user_fd, port_it->second);
                    } else {
                        ClientTunnel* tunnel = nullptr;
                        {
                            std::lock_guard<std::mutex> lock(g_map_mutex);
                            auto t_it = g_tunnels.find(fd);
                            if (t_it != g_tunnels.end()) {
                                tunnel = t_it->second;
                            }
                        }
                        
                        if (tunnel) {
                            if (!tunnel->ssl_connected) {
                                int ret = SSL_accept(tunnel->ssl);
                                if (ret == 1) {
                                    tunnel->ssl_connected = true;
                                    LOG_INFO_FMT_M(MOD_SERVER_SSL, "SSL handshake completed: IP=%s, FD=%d", tunnel->client_ip.c_str(), tunnel->fd);
                                    addPendingWriteFd(tunnel->fd);
                                    if (!tunnel->closing && !tunnel->pending_delete) {
                                        handleTunnelData(fd);
                                    }
                                } else {
                                    int err = SSL_get_error(tunnel->ssl, ret);
                                    if (err == SSL_ERROR_WANT_WRITE) {
                                        addPendingWriteFd(tunnel->fd);
                                    } else if (err != SSL_ERROR_WANT_READ) {
                                        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL accept failed: IP=%s, FD=%d, error=%d", tunnel->client_ip.c_str(), tunnel->fd, err);
                                        markTunnelClosing(tunnel);
                                    }
                                }
                            } else if (!tunnel->closing) {
                                handleTunnelData(fd);
                            }
                        } else {
                            {
                                std::lock_guard<std::mutex> lock(g_pending_close_mutex);
                                if (g_pending_close_fds.find(fd) == g_pending_close_fds.end()) {
                                    handleUserRead(fd);
                                }
                            }
                        }
                    }
                }
            }
            
            if (FD_ISSET(fd, &write_fds)) {
                ClientTunnel* tunnel = nullptr;
                {
                    std::lock_guard<std::mutex> lock(g_map_mutex);
                    auto t_it = g_tunnels.find(fd);
                    if (t_it != g_tunnels.end()) {
                        tunnel = t_it->second;
                    }
                }
                
                if (tunnel) {
                    if (!tunnel->ssl_connected) {
                        int ret = SSL_accept(tunnel->ssl);
                        if (ret == 1) {
                            tunnel->ssl_connected = true;
                            LOG_INFO_FMT_M(MOD_SERVER_SSL, "SSL handshake completed (write): IP=%s, FD=%d", tunnel->client_ip.c_str(), tunnel->fd);
                            addPendingWriteFd(tunnel->fd);
                            if (!tunnel->closing && !tunnel->pending_delete) {
                                handleTunnelData(fd);
                            }
                        } else {
                            int err = SSL_get_error(tunnel->ssl, ret);
                            if (err == SSL_ERROR_WANT_WRITE) {
                                addPendingWriteFd(tunnel->fd);
                            } else if (err != SSL_ERROR_WANT_READ) {
                                LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL accept failed (write): IP=%s, FD=%d, error=%d", tunnel->client_ip.c_str(), tunnel->fd, err);
                                markTunnelClosing(tunnel);
                            }
                        }
                    } else if (!tunnel->closing) {
                        handleTunnelWrite(fd);
                    }
                } else {
                    handleUserWrite(fd);
                }
            }
        }

        cleanupConnections();
    }
    
    SSL_CTX_free(ssl_ctx);
    
    delete g_thread_pool;
    g_thread_pool = nullptr;
    
    if (g_logger) {
        g_logger->info(MOD_SERVER_MAIN, "Shutdown completed");
        g_logger->close();
        delete g_logger;
        g_logger = nullptr;
    }
    
#ifdef _WIN32
    WSACleanup();
#endif
    
    return 0;
}