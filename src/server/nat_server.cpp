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
#include <condition_variable>
#include <functional>
#include <atomic>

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
#include <unistd.h>
#include <fcntl.h>
#include <sys/select.h>
#include <signal.h>
#endif

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/x509.h>

#define CTRL_PORT 9000
#define DEFAULT_PASSWORD "chirenat_pass"
#define MAX_CONNECTIONS 1024
#define MAX_WORKER_THREADS 20
#define DEFAULT_WORKER_THREADS 4
#define DEFAULT_BUF_SIZE 65536
#define MAX_BUF_SIZE 1048576
#define MIN_BUF_SIZE 4096

typedef enum {
    MSG_AUTH = 0x01,
    MSG_AUTH_ACK = 0x02,
    MSG_HEARTBEAT = 0x03,
    MSG_HEARTBEAT_ACK = 0x04,
    MSG_CONNECT = 0x05,
    MSG_CONNECT_ACK = 0x06,
    MSG_DATA = 0x07,
    MSG_CLOSE = 0x08
} MessageType;

struct PortMapping {
    int public_port;
    int local_port;
    int timeout;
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

struct Config {
    std::string password;
    std::vector<PortMapping> mappings;
    int heartbeat_interval;
    int heartbeat_timeout;
    int auth_timeout;
    int worker_threads;
    int buf_size;
    LogConfig log_config;
};

struct ClientTunnel;

struct UserConnection {
    int fd;
    int conn_id;
    int public_port;
    uint64_t last_active;
    Buffer send_buffer;
    std::atomic<bool> busy;
    std::atomic<bool> needs_close;
    ClientTunnel* tunnel;
};

struct ClientTunnel {
    int fd;
    SSL* ssl;
    std::string client_ip;
    bool authenticated;
    uint64_t connect_time;
    bool ssl_connected;
    uint64_t last_heartbeat;
    uint64_t last_active;
    Buffer recv_buffer;
    Buffer send_buffer;
    std::vector<UserConnection*> user_conns;
    std::atomic<bool> closing;
    std::atomic<int> active_workers;
};

static Config g_config;
static std::map<int, ClientTunnel*> g_tunnels;
static std::map<int, int> g_port_to_tunnel;
static std::vector<std::pair<int, int>> g_pending_conns;
static std::map<int, int> g_listen_fd_to_port;
static std::map<int, UserConnection*> g_user_fd_to_conn;
static std::map<int, UserConnection*> g_conn_id_to_conn;
static fd_set g_master_read, g_master_write;
static int g_max_fd = 0;
static ThreadPool* g_thread_pool = nullptr;
static std::mutex g_tunnel_mutex;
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

void initSSL() {
    SSL_library_init();
    OpenSSL_add_all_algorithms();
    SSL_load_error_strings();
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

bool sslWrite(SSL* ssl, const std::string& data, Buffer& send_buffer) {
    std::lock_guard<std::mutex> lock(g_tunnel_mutex);
    if (!data.empty()) {
        send_buffer.append(data);
    }

    while (!send_buffer.empty()) {
        int ret = SSL_write(ssl, send_buffer.c_str(), (int)send_buffer.size());
        if (ret > 0) {
            send_buffer.consume(ret);
        } else {
            int err = SSL_get_error(ssl, ret);
            if (err == SSL_ERROR_WANT_WRITE) {
                return true;
            }
            return false;
        }
    }
    return true;
}

bool sslRead(SSL* ssl, Buffer& buffer) {
    std::lock_guard<std::mutex> lock(g_tunnel_mutex);
    char buf[DEFAULT_BUF_SIZE];
    int ret = SSL_read(ssl, buf, sizeof(buf));
    if (ret > 0) {
        buffer.append(buf, ret);
        LOG_DEBUG_FMT_M(MOD_SERVER_SSL, "SSL read %d bytes", ret);
        return true;
    } else if (ret == 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL connection closed by peer");
        return false;
    } else {
        int err = SSL_get_error(ssl, ret);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            return true;
        } else if (err == SSL_ERROR_SYSCALL) {
            return true;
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

    return sslWrite(tunnel->ssl, msg, tunnel->send_buffer);
}

bool sendAuthAck(ClientTunnel* tunnel, bool success) {
    char result = success ? 1 : 0;
    return sendMessage(tunnel, MSG_AUTH_ACK, std::string(&result, 1));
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

void markTunnelClosing(ClientTunnel* tunnel) {
    tunnel->closing = true;
    for (UserConnection* uc : tunnel->user_conns) {
        uc->needs_close = true;
    }
}

void parseConfig(const std::string& filename) {
    g_config.password = DEFAULT_PASSWORD;
    g_config.heartbeat_interval = 3;
    g_config.heartbeat_timeout = 10;
    g_config.auth_timeout = 5;
    g_config.worker_threads = DEFAULT_WORKER_THREADS;
    g_config.buf_size = DEFAULT_BUF_SIZE;
    g_config.log_config.log_enable = true;
    g_config.log_config.log_level = LogLevel::INFO;
    g_config.log_config.log_path = "./log/";
    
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
                g_config.mappings.push_back({pub_port, loc_port, timeout});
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

    for (auto& pair : g_tunnels) {
        for (UserConnection* conn : pair.second->user_conns) {
            if (conn->fd == user_fd) {
                tunnel = pair.second;
                uc = conn;
                break;
            }
        }
        if (tunnel) break;
    }

    if (!tunnel || !uc || uc->busy) {
        return;
    }

    uc->busy = true;
    tunnel->active_workers++;
    int conn_id = uc->conn_id;
    int buf_size = g_config.buf_size;

    g_thread_pool->enqueue([tunnel, uc, conn_id, buf_size] {
        std::vector<char> buf(buf_size);
        int total_read = 0;
        bool is_closing = false;
        
        while (true) {
            int ret = recv(uc->fd, buf.data() + total_read, (int)(buf.size() - total_read), 0);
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
        
        if (total_read > 0 && tunnel->authenticated) {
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
            tunnel->send_buffer.append(msg);
            FD_SET(tunnel->fd, &g_master_write);
        }
        }
        
        if (is_closing) {
            uc->needs_close = true;
        }
        
        uc->busy = false;
        tunnel->active_workers--;
    });
}

void handleUserWrite(int user_fd) {
    auto conn_it = g_user_fd_to_conn.find(user_fd);
    if (conn_it == g_user_fd_to_conn.end()) return;

    UserConnection* uc = conn_it->second;
    ClientTunnel* tunnel = uc->tunnel;

    if (!tunnel || !uc || uc->send_buffer.empty()) {
        return;
    }

    while (!uc->send_buffer.empty()) {
        int ret = send(user_fd, uc->send_buffer.c_str(), (int)uc->send_buffer.size(), 0);
        if (ret > 0) {
            uc->send_buffer.consume(ret);
            uc->last_active = getTimestamp();
        } else if (ret == 0 || !wouldBlock()) {
            uc->needs_close = true;
            return;
        } else {
            break;
        }
    }

    if (uc->send_buffer.empty()) {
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
    auto t_it = g_tunnels.find(tunnel_fd);
    if (t_it == g_tunnels.end()) {
        LOG_ERROR_FMT_M(MOD_SERVER_FORWARD, "Tunnel not found for public port %d, tunnel_fd=%d", public_port, tunnel_fd);
        close_socket(user_fd);
        return;
    }
    
    ClientTunnel* tunnel = t_it->second;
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
    tunnel->user_conns.push_back(uc);
    g_user_fd_to_conn[user_fd] = uc;
    g_conn_id_to_conn[uc->conn_id] = uc;

    LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "New user connection: user_fd=%d, conn_id=%d, public_port=%d, tunnel_fd=%d", user_fd, uc->conn_id, public_port, tunnel_fd);

    FD_SET(user_fd, &g_master_read);
    if (user_fd > g_max_fd) g_max_fd = user_fd;

    if (!sendConnect(tunnel, uc->conn_id, public_port)) {
        uc->needs_close = true;
        markTunnelClosing(tunnel);
    }
}

void handleTunnelData(int fd) {
    auto it = g_tunnels.find(fd);
    if (it == g_tunnels.end()) return;

    ClientTunnel* tunnel = it->second;

    

    if (!sslRead(tunnel->ssl, tunnel->recv_buffer)) {
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Failed to read from tunnel: fd=%d, IP=%s", fd, tunnel->client_ip.c_str());
        markTunnelClosing(tunnel);
        return;
    }

    while (tunnel->recv_buffer.size() >= 6) {
        uint16_t type = ntohs(*(uint16_t*)tunnel->recv_buffer.c_str());
        uint32_t len = ntohl(*(uint32_t*)(tunnel->recv_buffer.c_str() + 2));

        if (tunnel->recv_buffer.size() < 6 + len) {
            break;
        }

        std::string payload = tunnel->recv_buffer.substr(6, len);
        tunnel->recv_buffer.consume(6 + len);
        tunnel->last_active = getTimestamp();

        switch (type) {
            case MSG_AUTH: {
                if (payload == g_config.password) {
                    tunnel->authenticated = true;
                    LOG_INFO_FMT_M(MOD_SERVER_AUTH, "Client authenticated: IP=%s, FD=%d", tunnel->client_ip.c_str(), tunnel->fd);

                    LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Binding port mappings for tunnel: FD=%d", tunnel->fd);
                    for (const auto& m : g_config.mappings) {
                        g_port_to_tunnel[m.public_port] = tunnel->fd;
                        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "  Bound public port %d -> tunnel FD %d", m.public_port, tunnel->fd);
                    }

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

                auto conn_it = g_conn_id_to_conn.find(conn_id);
                if (conn_it != g_conn_id_to_conn.end()) {
                    UserConnection* uc = conn_it->second;
                    uc->send_buffer.append(data);
                    uc->last_active = getTimestamp();
                    FD_SET(uc->fd, &g_master_write);
                }
                break;
            }
            case MSG_CLOSE: {
                if (payload.size() < 4) break;
                uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());

                auto conn_it = g_conn_id_to_conn.find(conn_id);
                if (conn_it != g_conn_id_to_conn.end()) {
                    conn_it->second->needs_close = true;
                }
                break;
            }
        }
    }
}

void handleTunnelWrite(int fd) {
    auto it = g_tunnels.find(fd);
    if (it == g_tunnels.end()) return;

    ClientTunnel* tunnel = it->second;
    if (tunnel->send_buffer.empty()) return;

    std::lock_guard<std::mutex> lock(g_tunnel_mutex);
    while (!tunnel->send_buffer.empty()) {
        size_t send_size = (std::min)((size_t)8192, tunnel->send_buffer.size());
        int ret = SSL_write(tunnel->ssl, tunnel->send_buffer.c_str(), (int)send_size);
        if (ret > 0) {
            tunnel->send_buffer.consume(ret);
        } else {
            int err = SSL_get_error(tunnel->ssl, ret);
            if (err == SSL_ERROR_WANT_WRITE) {
                break;
            } else {
                markTunnelClosing(tunnel);
                return;
            }
        }
    }
}

void cleanupConnections() {
    uint64_t now = getTimestamp();

    for (auto it = g_tunnels.begin(); it != g_tunnels.end(); ) {
        ClientTunnel* tunnel = it->second;
        int fd = tunnel->fd;

        // Check for auth/heartbeat timeout
        if (!tunnel->closing) {
            if (!tunnel->authenticated && tunnel->ssl_connected &&
                now - tunnel->connect_time > g_config.auth_timeout) {
                LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Authentication timeout: IP=%s, FD=%d, timeout=%ds", tunnel->client_ip.c_str(), fd, g_config.auth_timeout);
                markTunnelClosing(tunnel);
            }
            if (tunnel->authenticated &&
                now - tunnel->last_heartbeat > g_config.heartbeat_timeout) {
                LOG_ERROR_FMT_M(MOD_SERVER_HEARTBEAT, "Heartbeat timeout: IP=%s, FD=%d, last_heartbeat=%lld, timeout=%ds", tunnel->client_ip.c_str(), fd, tunnel->last_heartbeat, g_config.heartbeat_timeout);
                markTunnelClosing(tunnel);
            }
        }

        // If tunnel is closing, mark all user connections for cleanup
        if (tunnel->closing) {
            for (UserConnection* uc : tunnel->user_conns) {
                uc->needs_close = true;
            }
        }

        // Clean up user connections that need closing and aren't busy
        for (auto uc_it = tunnel->user_conns.begin(); uc_it != tunnel->user_conns.end(); ) {
            UserConnection* uc = *uc_it;

            // Check for connection timeout (only if not already closing)
            if (!uc->needs_close && !tunnel->closing) {
                for (const auto& m : g_config.mappings) {
                    if (m.public_port == uc->public_port &&
                        now - uc->last_active > m.timeout) {
                        uc->needs_close = true;
                        break;
                    }
                }
            }

            if (uc->needs_close && !uc->busy && uc->send_buffer.empty()) {
                FD_CLR(uc->fd, &g_master_read);
                FD_CLR(uc->fd, &g_master_write);
                close_socket(uc->fd);
                g_user_fd_to_conn.erase(uc->fd);
                g_conn_id_to_conn.erase(uc->conn_id);

                // Send close notification to client (only if tunnel is still active)
                if (!tunnel->closing && tunnel->authenticated) {
                    sendClose(tunnel, uc->conn_id);
                }

                delete uc;
                uc_it = tunnel->user_conns.erase(uc_it);
            } else {
                ++uc_it;
            }
        }

        // If tunnel is closing and all workers are done, clean it up
        if (tunnel->closing && tunnel->active_workers == 0) {
            // Clean up any remaining user connections (should be none at this point)
            for (auto uc_it = tunnel->user_conns.begin(); uc_it != tunnel->user_conns.end(); ) {
                UserConnection* uc = *uc_it;
                if (!uc->busy) {
                    FD_CLR(uc->fd, &g_master_read);
                    FD_CLR(uc->fd, &g_master_write);
                    close_socket(uc->fd);
                    g_user_fd_to_conn.erase(uc->fd);
                    g_conn_id_to_conn.erase(uc->conn_id);
                    delete uc;
                    uc_it = tunnel->user_conns.erase(uc_it);
                } else {
                    ++uc_it;
                }
            }

            // Only proceed if all user connections are cleaned up
            if (tunnel->user_conns.empty()) {
                // Clean up port mappings
                for (const auto& m : g_config.mappings) {
                    auto pt_it = g_port_to_tunnel.find(m.public_port);
                    if (pt_it != g_port_to_tunnel.end() && pt_it->second == fd) {
                        g_port_to_tunnel.erase(pt_it);
                    }
                }

                // Clean up pending connections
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

                FD_CLR(fd, &g_master_read);
                FD_CLR(fd, &g_master_write);

                SSL_shutdown(tunnel->ssl);
                SSL_free(tunnel->ssl);
                close_socket(fd);
                g_tunnels.erase(it);
                delete tunnel;

                LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Tunnel closed: IP=%s, FD=%d", tunnel->client_ip.c_str(), fd);
                it = g_tunnels.begin();
                continue;
            }
        }

        ++it;
    }
}

int main(int argc, char* argv[]) {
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
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Password: %s", g_config.password.c_str());
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Worker threads: %d", g_config.worker_threads);
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Buffer size: %d bytes", g_config.buf_size);
    
    LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Loading port mapping rules:");
    for (const auto& m : g_config.mappings) {
        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "  Public %d -> Local %d (timeout=%ds)", m.public_port, m.local_port, m.timeout);
    }
    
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
    
    for (const auto& m : g_config.mappings) {
        int fd = createListenSocket(m.public_port);
        if (fd < 0) {
            LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to create listen socket for port %d, port may be in use or permission denied", m.public_port);
            continue;
        }
        g_listen_fd_to_port[fd] = m.public_port;
        FD_SET(fd, &g_master_read);
        if (fd > g_max_fd) g_max_fd = fd;
        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Listening on public port %d, FD=%d", m.public_port, fd);
    }
    
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "ChireNat Server started successfully, max_fd=%d", g_max_fd);
    
    while (true) {
        fd_set read_fds = g_master_read;
        fd_set write_fds = g_master_write;
        
        struct timeval timeout;
        timeout.tv_sec = 1;
        timeout.tv_usec = 0;
        
        int ret = select(g_max_fd + 1, &read_fds, &write_fds, nullptr, &timeout);
        if (ret < 0) {
            LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "Select error, errno=%d", errno);
            break;
        }
        
        if (ret == 0) {
            cleanupConnections();
            continue;
        }
        
        LOG_DEBUG_FMT_M(MOD_SERVER_EPOLL, "Select returned %d active fds", ret);
        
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
                    tunnel->active_workers = 0;
                    
                    g_tunnels[client_fd] = tunnel;
                    
                    FD_SET(client_fd, &g_master_read);
                    FD_SET(client_fd, &g_master_write);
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
                        auto t_it = g_tunnels.find(fd);
                        if (t_it != g_tunnels.end()) {
                            ClientTunnel* tunnel = t_it->second;

                            if (!tunnel->ssl_connected) {
                                int ret = SSL_accept(tunnel->ssl);
                                if (ret == 1) {
                                    tunnel->ssl_connected = true;
                                    LOG_INFO_FMT_M(MOD_SERVER_SSL, "SSL handshake completed: IP=%s, FD=%d", tunnel->client_ip.c_str(), tunnel->fd);
                                } else {
                                    int err = SSL_get_error(tunnel->ssl, ret);
                                    if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
                                        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL accept failed: IP=%s, FD=%d, error=%d", tunnel->client_ip.c_str(), tunnel->fd, err);
                                        markTunnelClosing(tunnel);
                                    }
                                }
                            } else if (!tunnel->closing) {
                                handleTunnelData(fd);
                            }
                        } else {
                            handleUserRead(fd);
                        }
                    }
                }
            }

            if (FD_ISSET(fd, &write_fds)) {
                auto t_it = g_tunnels.find(fd);
                if (t_it != g_tunnels.end()) {
                    ClientTunnel* tunnel = t_it->second;

                    if (!tunnel->ssl_connected) {
                        int ret = SSL_accept(tunnel->ssl);
                        if (ret == 1) {
                            tunnel->ssl_connected = true;
                            LOG_INFO_FMT_M(MOD_SERVER_SSL, "SSL handshake completed: IP=%s, FD=%d", tunnel->client_ip.c_str(), tunnel->fd);
                        } else {
                            int err = SSL_get_error(tunnel->ssl, ret);
                            if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
                                LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL accept failed: IP=%s, FD=%d, error=%d", tunnel->client_ip.c_str(), tunnel->fd, err);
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
