// ChireNat Server - 商业化可靠性版本
//
// 架构说明（P1 改造）：
//  1. Linux 下使用 epoll LT 事件驱动（Windows 回退到 select），替代 select 全量扫描
//  2. 数据面单线程化：所有 socket 的 SSL 读写都在主事件循环内完成，
//     彻底移除 busy/active_workers/pending_fds 等多线程同步补丁，消除 use-after-free
//  3. 线程池仅用于阻塞型 Token 认证 API 调用（异步认证，不阻塞主循环）
//  4. 端到端背压链：
//     - tunnel data 缓冲高水位 -> 暂停读取该隧道全部 user 连接
//     - uc->send_buffer 高水位 -> 向客户端发送 MSG_PAUSE，客户端暂停读本地服务
//     - 客户端 lc 缓冲高水位 -> 客户端发 MSG_PAUSE，服务端暂停读对应 user 连接
//  5. 控制消息（心跳/ACK/CLOSE/PAUSE）独立缓冲区优先发送，避免被大流量数据饿死
//
// P0 修复：
//  - 统一消息长度上限 MAX_MESSAGE_LEN，超限断开隧道而不是退出/内存失控
//  - Token 认证期间挂起 auth 超时计时，修复 API 慢时认证被误杀
//  - 端口映射冲突防御：已被其他隧道占用的端口拒绝绑定，防止多租户串流
//  - 认证失败 IP 限速；移除密码日志输出
//  - g_running 使用 atomic；SIGTERM/SIGINT 优雅退出
//
// P2 运营能力：
//  - 每连接/每隧道流量统计 + 周期性运行指标日志（计费数据基础）
//  - 每隧道带宽限速（Token Bucket，BANDWIDTH_LIMIT_KBPS）
//  - Token 验证结果本地缓存（API 高可用降级）
//  - HEARTBEAT_TIMEOUT/AUTH_TIMEOUT 等参数全部可配置

#include <iostream>
#include <cstring>
#include <map>
#include <unordered_map>
#include <set>
#include <vector>
#include <string>
#include <mutex>
#include <deque>
#include <chrono>
#include <algorithm>
#include <thread>
#include <queue>
#include <condition_variable>
#include <functional>
#include <atomic>
#include <sstream>
#include <csignal>
#include <cstdlib>
#include <cerrno>
#include <cstdio>

#include <chirenat/thread_pool.h>
#include <chirenat/logger.h>

#ifdef _WIN32
#define FD_SETSIZE 1024
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "crypt32.lib")
#else
#include <sys/socket.h>
#include <sys/epoll.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <execinfo.h>
#endif

#include <chirenat/openssl_compat.h>
#include <openssl/x509.h>

// ============================ 协议常量 ============================

typedef enum {
    MSG_AUTH = 0x01,
    MSG_AUTH_ACK = 0x02,
    MSG_HEARTBEAT = 0x03,
    MSG_HEARTBEAT_ACK = 0x04,
    MSG_CONNECT = 0x05,
    MSG_CONNECT_ACK = 0x06,
    MSG_DATA = 0x07,
    MSG_CLOSE = 0x08,
    MSG_MAPPING_CONFIG = 0x09,
    MSG_PAUSE = 0x0A,       // 高水位暂停：server->client 暂停读本地服务；client->server 暂停读 user fd
    MSG_RESUME = 0x0B       // 低水位恢复
} MessageType;

#define MSG_HEADER_SIZE 6
// P0: 双端统一消息上限 2MB，超过视为协议错误并断开隧道
#define MAX_MESSAGE_LEN (2 * 1024 * 1024)

#define MAX_CONNECTIONS 1024        // 监听 backlog
#define MAX_USER_CONNS 10000        // 全局用户连接数上限（防资源耗尽）
#define MAX_PENDING_CONNS 10000     // 等待认证的连接上限
#define MAX_WORKER_THREADS 20
#define DEFAULT_WORKER_THREADS 2
#define MIN_BUF_SIZE 4096
#define MAX_BUF_SIZE 1048576
#define DEFAULT_BUF_SIZE 65536
#define HANDSHAKE_TIMEOUT 15        // SSL 握手超时（秒）
#define PENDING_CONN_TIMEOUT 30     // 等待隧道认证的 user 连接超时（秒）
#define LOCAL_CONNECT_TIMEOUT 5     // 客户端连接本地服务超时（秒）
#define HTTP_IDLE_TIMEOUT 3600      // 未显式配置的 HTTP 长响应空闲超时（秒）

// ============================ 平台工具 ============================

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
    int timeout = 0;               // 0=按协议使用默认空闲超时
    std::string local_host;
    std::string protocol;
};

// 域名路由：二级域名 + 共享端口 -> 后端 IP:Port（来自后端 API domain_routes）
struct DomainRoute {
    std::string full_domain;    // 完整域名，如 test1.chire.com
    int public_port = 0;        // 共享公网端口
    std::string backend_ip;    // 客户端内网服务 IP
    int backend_port = 0;      // 客户端内网服务端口
    std::string service_protocol;  // tcp/http/https/mysql
    int bandwidth_limit_kbps = 0;
    int max_connections = 0;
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

    void clear() {
        data.clear();
        read_pos = 0;
    }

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

    std::string substr(size_t pos, size_t len) const {
        if (read_pos + pos >= data.size()) return "";
        size_t actual_len = (read_pos + pos + len > data.size()) ? (data.size() - read_pos - pos) : len;
        return data.substr(read_pos + pos, actual_len);
    }
};

// ============================ 事件循环 ============================
// Linux: epoll LT；Windows: select 回退（保持 Windows 构建可用）

struct FdEvent {
    int fd;
    bool readable;
    bool writable;
};

class EventLoop {
public:
    bool init() {
#ifdef _WIN32
        FD_ZERO(&m_master_read);
        FD_ZERO(&m_master_write);
        m_max_fd = 0;
        return true;
#else
        m_epfd = epoll_create1(0);
        return m_epfd >= 0;
#endif
    }

    // 设置 fd 的读写关注（不存在则注册）
    bool setInterest(int fd, bool read, bool write) {
#ifdef _WIN32
        // 注意：FD_SETSIZE 是 fd_set 容纳的 fd 数量上限，不是 fd 值的上限
        // fd 值可以是任意正整数，只要已注册总数不超过 FD_SETSIZE 即可
        if (m_registered.size() >= FD_SETSIZE) {
            LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "fd set full (%d >= %d), cannot register fd=%d",
                (int)m_registered.size(), (int)FD_SETSIZE, fd);
            return false;
        }
        if (read) FD_SET(fd, &m_master_read); else FD_CLR(fd, &m_master_read);
        if (write) FD_SET(fd, &m_master_write); else FD_CLR(fd, &m_master_write);
        if (fd > m_max_fd) m_max_fd = fd;
        m_registered[fd] = (read ? 1u : 0u) | (write ? 2u : 0u);
        return true;
#else
        uint32_t ev = 0;
        if (read) ev |= EPOLLIN;
        if (write) ev |= EPOLLOUT;
        auto it = m_registered.find(fd);
        if (it == m_registered.end()) {
            epoll_event ee;
            memset(&ee, 0, sizeof(ee));
            ee.events = ev;
            ee.data.fd = fd;
            if (epoll_ctl(m_epfd, EPOLL_CTL_ADD, fd, &ee) != 0) {
                LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "epoll ADD fd=%d failed, errno=%d", fd, errno);
                return false;
            }
            m_registered[fd] = ev;
        } else if (it->second != ev) {
            epoll_event ee;
            memset(&ee, 0, sizeof(ee));
            ee.events = ev;
            ee.data.fd = fd;
            if (epoll_ctl(m_epfd, EPOLL_CTL_MOD, fd, &ee) != 0) {
                LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "epoll MOD fd=%d failed, errno=%d", fd, errno);
                return false;
            }
            it->second = ev;
        }
        return true;
#endif
    }

    void remove(int fd) {
#ifdef _WIN32
        FD_CLR(fd, &m_master_read);
        FD_CLR(fd, &m_master_write);
        m_registered.erase(fd);
        // 重新计算 max_fd（remove 较少发生，可接受 O(n)）
        m_max_fd = 0;
        for (const auto& kv : m_registered) {
            if (kv.first > m_max_fd) m_max_fd = kv.first;
        }
#else
        epoll_ctl(m_epfd, EPOLL_CTL_DEL, fd, nullptr);
        m_registered.erase(fd);
#endif
    }

    int wait(std::vector<FdEvent>& events, int timeout_ms) {
        events.clear();
#ifdef _WIN32
        fd_set r = m_master_read;
        fd_set w = m_master_write;
        struct timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int ret = select(m_max_fd + 1, &r, &w, nullptr, &tv);
        if (ret <= 0) return ret;
        for (const auto& kv : m_registered) {
            int fd = kv.first;
            bool readable = FD_ISSET(fd, &r) != 0;
            bool writable = FD_ISSET(fd, &w) != 0;
            if (readable || writable) {
                events.push_back({ fd, readable, writable });
            }
        }
        return (int)events.size();
#else
        epoll_event evs[256];
        int n = epoll_wait(m_epfd, evs, 256, timeout_ms);
        for (int i = 0; i < n; i++) {
            events.push_back({ evs[i].data.fd,
                               (evs[i].events & (EPOLLIN | EPOLLERR | EPOLLHUP)) != 0,
                               (evs[i].events & (EPOLLOUT | EPOLLERR | EPOLLHUP)) != 0 });
        }
        return n;
#endif
    }

private:
#ifdef _WIN32
    fd_set m_master_read;
    fd_set m_master_write;
    int m_max_fd = 0;
#else
    int m_epfd = -1;
#endif
    std::map<int, uint32_t> m_registered;
};

// ============================ 配置 ============================

struct Config {
    std::string password;
    std::vector<PortMapping> mappings;
    int heartbeat_timeout;
    int auth_timeout;
    int worker_threads;
    int buf_size;
    size_t send_watermark;      // 高水位（字节）
    int bandwidth_limit_kbps;   // 每隧道限速，0=不限
    int auth_max_failures;      // IP 认证失败阈值
    int auth_ban_seconds;       // 认证失败封禁时长
    int token_cache_ttl;        // token 缓存 TTL（秒）
    int stats_interval;         // 运行指标日志间隔（秒）
    int ctrl_port;
    LogConfig log_config;
    bool use_token_auth;
    std::string api_server_url;
    int api_server_port;
    std::string api_key;
};

// ============================ 连接对象 ============================

struct ClientTunnel;

struct UserConnection {
    int fd = -1;
    int conn_id = 0;
    int public_port = 0;
    uint64_t last_active = 0;
    ClientTunnel* tunnel = nullptr;
    Buffer send_buffer;          // client -> user 方向数据
    bool sent_down_pause = false;  // 已向客户端发送 MSG_PAUSE（用户读得慢）
    bool upstream_paused = false;  // 客户端请求暂停读取 user fd（本地服务读得慢）
    bool closing = false;
    uint64_t bytes_up = 0;       // user -> client
    uint64_t bytes_down = 0;     // client -> user
    // 域名路由：首包窥探状态
    bool domain_pending = false; // 等待首包提取域名
    std::string peek_buffer;     // 首包数据（窥探后暂存，域名路由完成后转发）
    bool tls_mismatch_warned = false;  // 已提示过 https/http 协议错配（每连接一次）

    UserConnection() = default;
    ~UserConnection() = default;
    UserConnection(const UserConnection&) = delete;
    UserConnection& operator=(const UserConnection&) = delete;
};

struct ClientTunnel {
    int fd = -1;
    SSL* ssl = nullptr;
    std::string client_ip;
    int user_id = 0;                 // 用户ID（Token认证返回）
    bool authenticated = false;
    bool ssl_connected = false;
    bool auth_in_progress = false;   // Token 异步认证进行中（挂起 auth 超时）
    uint64_t auth_generation = 0;    // 认证代际，防止 fd 复用导致旧结果误投递
    uint64_t connect_time = 0;
    uint64_t last_heartbeat = 0;
    Buffer recv_buffer;
    Buffer ctrl_buffer;              // 控制消息（优先发送）
    Buffer data_buffer;              // 批量数据
    std::vector<UserConnection*> user_conns;
    std::vector<TunnelMapping> mappings;
    std::vector<DomainRoute> domain_routes;   // 域名路由（共享端口场景）
    bool reads_paused = false;       // data_buffer 高水位，暂停读全部 user fd
    bool rate_limited = false;       // 带宽限速触发
    double rate_tokens = 0;
    uint64_t rate_last_refill = 0;
    bool closing = false;
    uint64_t bytes_up = 0;
    uint64_t bytes_down = 0;

    // 用户套餐配额（Token 认证返回，用于限制资源使用）
    int quota_max_connections = 0;   // 最大并发连接数，0=不限
    int quota_max_tunnels = 0;       // 最大隧道数，0=不限
    int quota_bandwidth_kbps = 0;    // 带宽上限KB/s，0=不限
    int quota_daily_traffic_mb = 0;  // 每日流量上限MB，0=不限

    ClientTunnel() = default;
    ~ClientTunnel() = default;
    ClientTunnel(const ClientTunnel&) = delete;
    ClientTunnel& operator=(const ClientTunnel&) = delete;
};

struct TokenVerifyResult {
    bool valid = false;
    int user_id = 0;
    std::string username;
    std::vector<TunnelMapping> mappings;
    std::vector<DomainRoute> domain_routes;   // 域名路由列表
    // 套餐配额
    int quota_max_connections = 0;   // 最大并发连接数，0=不限
    int quota_max_tunnels = 0;       // 最大隧道数，0=不限
    int quota_bandwidth_kbps = 0;    // 带宽上限KB/s，0=不限
    int quota_daily_traffic_mb = 0;  // 每日流量上限MB，0=不限
    std::string quota_plan_name;
    int quota_plan_level = 0;
    std::string message;
};

// ============================ 全局状态 ============================

// 前向声明（closeTunnel 中调用 cleanupDomainRoutes，定义在后）
void cleanupDomainRoutes(ClientTunnel* t);

static Config g_config;
static EventLoop g_loop;
static std::map<int, ClientTunnel*> g_tunnels;
static std::map<int, int> g_port_to_tunnel;
static std::map<int, int> g_listen_fd_to_port;
static std::map<int, int> g_port_to_listen_fd;

// 域名路由：共享端口场景下，(full_domain, public_port) -> tunnel_fd
struct DomainRouteKey {
    std::string domain;
    int public_port;
    bool operator<(const DomainRouteKey& o) const {
        if (public_port != o.public_port) return public_port < o.public_port;
        return domain < o.domain;
    }
};
static std::map<DomainRouteKey, int> g_domain_to_tunnel;      // (domain, port) -> tunnel_fd
static std::set<int> g_domain_shared_ports;                     // 有域名路由的共享端口集合
static std::map<int, UserConnection*> g_user_fd_to_conn;
static std::map<int, UserConnection*> g_conn_id_to_conn;
static std::map<int, std::vector<TunnelMapping>> g_tunnel_mappings;
// 用户ID -> 活跃隧道数（用于 max_tunnels 限制）
static std::map<int, int> g_user_tunnel_count;

struct PendingConn {
    int fd;
    int public_port;
    uint64_t accepted_at;
};
static std::vector<PendingConn> g_pending_conns;

static int g_ctrl_fd = -1;
static int g_next_conn_id = 1;
static ThreadPool* g_thread_pool = nullptr;
static std::atomic<bool> g_running{ true };
static SSL_CTX* g_ssl_ctx_global = nullptr;

// 异步认证结果队列（线程池 -> 主循环）
struct AuthResultMsg {
    int fd;
    uint64_t generation;
    bool ok;
    TokenVerifyResult result;
};
static std::mutex g_auth_result_mutex;
static std::deque<AuthResultMsg> g_auth_results;

// 认证失败限速：ip -> {失败次数, 窗口起始, 封禁截止}
struct AuthFailState {
    int failures = 0;
    uint64_t window_start = 0;
    uint64_t banned_until = 0;
};
static std::map<std::string, AuthFailState> g_auth_failures;

// Token 缓存：token -> {结果, 过期时间}
struct TokenCacheEntry {
    TokenVerifyResult result;
    uint64_t expire_at = 0;
};
static std::map<std::string, TokenCacheEntry> g_token_cache;

// 运行统计
struct Stats {
    uint64_t bytes_up = 0;
    uint64_t bytes_down = 0;
    uint64_t auth_success = 0;
    uint64_t auth_failures = 0;
    uint64_t tunnels_opened = 0;
    uint64_t user_conns_opened = 0;
};
static Stats g_stats;
static uint64_t g_last_stats_bytes_up = 0;
static uint64_t g_last_stats_bytes_down = 0;

Logger* g_logger = nullptr;
std::atomic<bool> g_log_enabled(false);
std::atomic<int> g_log_level(1);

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
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#endif
}

void setSocketOptions(int fd) {
    int buf_size = 262144;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, (const char*)&buf_size, sizeof(buf_size));
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (const char*)&buf_size, sizeof(buf_size));
    int nodelay = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));
}

// ============================ 配置解析 ============================

void parseConfig(const std::string& filename) {
    g_config.password = "chirenat_pass";
    g_config.heartbeat_timeout = 15;
    g_config.auth_timeout = 5;
    g_config.worker_threads = DEFAULT_WORKER_THREADS;
    g_config.buf_size = DEFAULT_BUF_SIZE;
    g_config.send_watermark = 8 * 1024 * 1024;
    g_config.bandwidth_limit_kbps = 0;
    g_config.auth_max_failures = 5;
    g_config.auth_ban_seconds = 60;
    g_config.token_cache_ttl = 60;
    g_config.stats_interval = 60;
    g_config.ctrl_port = 9000;
    g_config.log_config.log_enable = true;
    g_config.log_config.log_level = LogLevel::INFO;
    g_config.log_config.log_path = "./log/";
    g_config.use_token_auth = false;
    g_config.api_server_url = "127.0.0.1";
    g_config.api_server_port = 8000;
    g_config.api_key = "";

    FILE* fp = fopen(filename.c_str(), "r");
    if (!fp) {
        return;
    }

    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        line[strcspn(line, "\r\n")] = 0;

        if (line[0] == '#' || line[0] == '\0' || line[0] == ';') continue;

        char* eq_pos = strchr(line, '=');
        if (!eq_pos) continue;

        char* key = line;
        while (*key && (*key == ' ' || *key == '\t')) key++;

        char* key_end = eq_pos - 1;
        while (key_end >= key && (*key_end == ' ' || *key_end == '\t')) key_end--;
        *(key_end + 1) = '\0';

        char* value = eq_pos + 1;
        while (*value && (*value == ' ' || *value == '\t')) value++;

        // 去除行内注释（# 或 ; 之后的内容）并清理尾部空白
        for (char* p = value; *p; ++p) {
            if (*p == '#' || *p == ';') { *p = '\0'; break; }
        }
        char* vend = value + strlen(value);
        while (vend > value && (vend[-1] == ' ' || vend[-1] == '\t')) *--vend = '\0';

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
        } else if (strcmp(key, "CTRL_PORT") == 0) {
            int port = atoi(value);
            if (port > 0 && port < 65536) g_config.ctrl_port = port;
        } else if (strcmp(key, "WORKER_THREADS") == 0) {
            int threads = atoi(value);
            if (threads > 0 && threads <= MAX_WORKER_THREADS) g_config.worker_threads = threads;
        } else if (strcmp(key, "BUF_SIZE") == 0) {
            int buf = atoi(value);
            if (buf >= MIN_BUF_SIZE && buf <= MAX_BUF_SIZE) g_config.buf_size = buf;
        } else if (strcmp(key, "HEARTBEAT_TIMEOUT") == 0) {
            int t = atoi(value);
            if (t >= 3) g_config.heartbeat_timeout = t;
        } else if (strcmp(key, "AUTH_TIMEOUT") == 0) {
            int t = atoi(value);
            if (t >= 3) g_config.auth_timeout = t;
        } else if (strcmp(key, "SEND_WATERMARK_MB") == 0) {
            int mb = atoi(value);
            if (mb >= 1 && mb <= 256) g_config.send_watermark = (size_t)mb * 1024 * 1024;
        } else if (strcmp(key, "BANDWIDTH_LIMIT_KBPS") == 0) {
            g_config.bandwidth_limit_kbps = atoi(value);
            if (g_config.bandwidth_limit_kbps < 0) g_config.bandwidth_limit_kbps = 0;
        } else if (strcmp(key, "AUTH_MAX_FAILURES") == 0) {
            int n = atoi(value);
            if (n >= 1) g_config.auth_max_failures = n;
        } else if (strcmp(key, "AUTH_BAN_SECONDS") == 0) {
            int n = atoi(value);
            if (n >= 0) g_config.auth_ban_seconds = n;
        } else if (strcmp(key, "TOKEN_CACHE_TTL") == 0) {
            int n = atoi(value);
            if (n >= 0) g_config.token_cache_ttl = n;
        } else if (strcmp(key, "STATS_INTERVAL") == 0) {
            int n = atoi(value);
            if (n >= 10) g_config.stats_interval = n;
        } else if (strcmp(key, "LOG_ENABLE") == 0) {
            g_config.log_config.log_enable = (strcmp(value, "1") == 0 || strcmp(value, "true") == 0);
        } else if (strcmp(key, "LOG_LEVEL") == 0) {
            if (strcmp(value, "DEBUG") == 0) g_config.log_config.log_level = LogLevel::DEBUG;
            else if (strcmp(value, "INFO") == 0) g_config.log_config.log_level = LogLevel::INFO;
            else if (strcmp(value, "WARN") == 0) g_config.log_config.log_level = LogLevel::WARN;
            else if (strcmp(value, "ERROR") == 0) g_config.log_config.log_level = LogLevel::LOG_ERROR;
        } else if (strcmp(key, "LOG_PATH") == 0) {
            g_config.log_config.log_path = value;
            if (!g_config.log_config.log_path.empty() && g_config.log_config.log_path.back() != '/') {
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
                if (colon) timeout = atoi(colon + 1);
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

// ============================ SSL ============================

void initSSL() {
    chirenat::openssl::init();
}

SSL_CTX* createSSLContext() {
    const SSL_METHOD* method = TLS_server_method();
    SSL_CTX* ctx = SSL_CTX_new(method);
    if (!ctx) {
        LOG_ERROR_M(MOD_SERVER_SSL, "Failed to create SSL context");
        return nullptr;
    }

    SSL_CTX_set_options(ctx, SSL_OP_ALL | SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3);
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_max_proto_version(ctx, TLS1_3_VERSION);
    // 非阻塞 SSL_write 缓冲重试所需模式
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);

    if (SSL_CTX_use_certificate_file(ctx, "certs/server.crt", SSL_FILETYPE_PEM) <= 0) {
        LOG_ERROR_M(MOD_SERVER_SSL, "Failed to load certificate file: certs/server.crt");
        SSL_CTX_free(ctx);
        return nullptr;
    }

    if (SSL_CTX_use_PrivateKey_file(ctx, "certs/server.key", SSL_FILETYPE_PEM) <= 0) {
        LOG_ERROR_M(MOD_SERVER_SSL, "Failed to load private key file: certs/server.key");
        SSL_CTX_free(ctx);
        return nullptr;
    }

    if (!SSL_CTX_check_private_key(ctx)) {
        LOG_ERROR_M(MOD_SERVER_SSL, "Private key does not match certificate");
        SSL_CTX_free(ctx);
        return nullptr;
    }

    return ctx;
}

// 非阻塞 SSL 读：把可用数据全部读入 out。返回 false 表示连接 fatal 错误
bool sslReadAll(SSL* ssl, Buffer& out) {
    char buf[65536];
    for (int i = 0; i < 16; i++) {   // 每次事件最多读 1MB，保证公平调度
        int ret = SSL_read(ssl, buf, sizeof(buf));
        if (ret > 0) {
            out.append(buf, ret);
            continue;
        }
        int err = SSL_get_error(ssl, ret);
        if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
            return true;
        }
        if (err == SSL_ERROR_ZERO_RETURN) {
            LOG_ERROR_M(MOD_SERVER_SSL, "SSL connection closed by peer");
            return false;
        }
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL read error: %d", err);
        return false;
    }
    return true;
}

// 非阻塞 SSL 写：直接从 Buffer 内存发送（零整缓冲拷贝）
// 返回 1=全部发送完  0=暂时阻塞（保留剩余）  -1=致命错误
int flushBufferToSSL(SSL* ssl, Buffer& buf, size_t max_bytes) {
    size_t charged = 0;
    while (!buf.empty()) {
        if (max_bytes > 0 && charged >= max_bytes) return 0;
        size_t chunk = buf.size();
        if (chunk > 65536) chunk = 65536;
        if (max_bytes > 0 && charged + chunk > max_bytes) chunk = max_bytes - charged;
        int ret = SSL_write(ssl, buf.c_str(), (int)chunk);
        if (ret > 0) {
            buf.consume((size_t)ret);
            charged += (size_t)ret;
            continue;
        }
        int err = SSL_get_error(ssl, ret);
        if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
            return 0;
        }
        LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL write error: %d", err);
        return -1;
    }
    return 1;
}

// ============================ 事件关注管理 ============================

void updateTunnelInterest(ClientTunnel* t) {
    if (!t->ssl_connected) {
        g_loop.setInterest(t->fd, true, true);   // 握手阶段双向关注
        return;
    }
    bool read = !t->closing;
    bool write = !t->closing && (!t->ctrl_buffer.empty() || !t->data_buffer.empty());
    g_loop.setInterest(t->fd, read, write);
}

void updateUserInterest(UserConnection* uc) {
    ClientTunnel* t = uc->tunnel;
    bool read = !uc->closing && !uc->upstream_paused && !(t && t->reads_paused);
    bool write = !uc->send_buffer.empty();
    g_loop.setInterest(uc->fd, read, write);
}

// ============================ 隧道消息发送 ============================

// ctrl=true: 控制消息（心跳/ACK/CLOSE/PAUSE 等），优先发送，不被大流量数据阻塞
void tunnelSend(ClientTunnel* t, uint16_t type, const std::string& payload, bool ctrl = true) {
    if (t->closing) return;
    uint16_t type_be = htons(type);
    uint32_t len_be = htonl((uint32_t)payload.size());
    Buffer& out = ctrl ? t->ctrl_buffer : t->data_buffer;
    out.append((const char*)&type_be, 2);
    out.append((const char*)&len_be, 4);
    out.append(payload);
    updateTunnelInterest(t);
}

void sendAuthAck(ClientTunnel* t, bool success) {
    char result = success ? 1 : 0;
    tunnelSend(t, MSG_AUTH_ACK, std::string(&result, 1));
}

void sendHeartbeatAck(ClientTunnel* t) {
    tunnelSend(t, MSG_HEARTBEAT_ACK, "");
}

void sendConnect(ClientTunnel* t, int conn_id, int public_port,
                  const std::string& backend_ip = "", int backend_port = 0) {
    std::string payload;
    uint32_t conn_id_be = htonl((uint32_t)conn_id);
    uint16_t pub_port_be = htons((uint16_t)public_port);
    payload.append((const char*)&conn_id_be, 4);
    payload.append((const char*)&pub_port_be, 2);
    // 域名路由扩展：携带 backend_ip:port（非空时客户端直接连接该地址，不再查本地映射表）
    if (!backend_ip.empty() && backend_port > 0) {
        // 格式：flags(1) + ip_len(1) + ip + port(2)
        uint8_t flags = 1;  // 1=携带 backend 信息
        payload.append((const char*)&flags, 1);
        uint8_t ip_len = (uint8_t)backend_ip.size();
        payload.append((const char*)&ip_len, 1);
        payload.append(backend_ip);
        uint16_t bp_be = htons((uint16_t)backend_port);
        payload.append((const char*)&bp_be, 2);
    }
    tunnelSend(t, MSG_CONNECT, payload);
}

void sendConnControl(ClientTunnel* t, uint16_t type, int conn_id) {
    uint32_t conn_id_be = htonl((uint32_t)conn_id);
    tunnelSend(t, type, std::string((const char*)&conn_id_be, 4));
}

void sendMappingConfig(ClientTunnel* t, const std::vector<TunnelMapping>& mappings) {
    std::string payload;
    uint16_t count_be = htons((uint16_t)mappings.size());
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
        if (host_len > 0) payload.append(m.local_host);
    }
    tunnelSend(t, MSG_MAPPING_CONFIG, payload);
}

// ============================ 带宽限速（P2） ============================

// 从隧道令牌桶取配额；返回实际允许发送的字节数
// 优先使用隧道套餐配额带宽限制，否则回退全局配置
size_t takeBudget(ClientTunnel* t, size_t want) {
    // 套餐配额优先 > 全局配置回退 > 不限速
    int bw_limit = t->quota_bandwidth_kbps;
    if (bw_limit <= 0) bw_limit = g_config.bandwidth_limit_kbps;
    if (bw_limit <= 0) return want;
    uint64_t now = getTimestampMs();
    double rate = bw_limit * 1024.0;   // bytes/s
    if (t->rate_last_refill == 0) {
        t->rate_last_refill = now;
        t->rate_tokens = rate;   // 初始满桶
    }
    double elapsed = (double)(now - t->rate_last_refill) / 1000.0;
    if (elapsed > 0) {
        t->rate_tokens += rate * elapsed;
        if (t->rate_tokens > rate) t->rate_tokens = rate;
        t->rate_last_refill = now;
    }
    if (t->rate_tokens < 1.0) {
        t->rate_limited = true;
        return 0;
    }
    double grant = (t->rate_tokens < (double)want) ? t->rate_tokens : (double)want;
    t->rate_tokens -= grant;
    t->rate_limited = (grant < (double)want);
    return (size_t)grant;
}

// ============================ 连接关闭 ============================

void closeUserConn(UserConnection* uc, bool notify_client);
void processPendingConnections(ClientTunnel* t);  // 前置声明：认证完成后处理 pending 用户连接
void handleUserConnection(int user_fd, int public_port);  // 前置声明：processPendingConnections 复用接入逻辑
bool attachDomainConnection(UserConnection* uc, ClientTunnel* t, const std::string& domain,
                            const std::string& backend_ip, int backend_port);  // 前置声明

void closeTunnel(ClientTunnel* t) {
    if (t->closing) return;
    t->closing = true;
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Tunnel closing: IP=%s, FD=%d, user_conns=%d",
        t->client_ip.c_str(), t->fd, (int)t->user_conns.size());

    // 关闭全部用户连接（单线程数据面，无 worker 引用，可安全立即删除）
    std::vector<UserConnection*> conns = t->user_conns;
    t->user_conns.clear();
    for (UserConnection* uc : conns) {
        closeUserConn(uc, false);
    }

    // 清理域名路由（共享端口）
    cleanupDomainRoutes(t);

    // 释放端口映射（防冲突版：仅释放属于本隧道的端口）
    std::set<int> freed_ports;
    auto tm_it = g_tunnel_mappings.find(t->fd);
    if (tm_it != g_tunnel_mappings.end()) {
        for (const auto& m : tm_it->second) {
            auto pt_it = g_port_to_tunnel.find(m.tunnel_port);
            if (pt_it != g_port_to_tunnel.end() && pt_it->second == t->fd) {
                g_port_to_tunnel.erase(pt_it);
                freed_ports.insert(m.tunnel_port);
                auto lf_it = g_port_to_listen_fd.find(m.tunnel_port);
                if (lf_it != g_port_to_listen_fd.end()) {
                    int listen_fd = lf_it->second;
                    // 密码模式下 config 预绑定端口不关闭；动态端口关闭
                    bool is_config_port = false;
                    for (const auto& cm : g_config.mappings) {
                        if (cm.public_port == m.tunnel_port) { is_config_port = true; break; }
                    }
                    if (!is_config_port) {
                        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Closing dynamic listen socket for port %d, FD=%d",
                            m.tunnel_port, listen_fd);
                        g_loop.remove(listen_fd);
                        close_socket(listen_fd);
                        g_port_to_listen_fd.erase(lf_it);
                        g_listen_fd_to_port.erase(listen_fd);
                    }
                }
            }
        }
        g_tunnel_mappings.erase(tm_it);
    }

    // 仅清理等待「本隧道刚释放端口」的 pending 连接，避免误伤其他隧道的等待连接
    if (!freed_ports.empty()) {
        for (auto pit = g_pending_conns.begin(); pit != g_pending_conns.end(); ) {
            if (freed_ports.count(pit->public_port)) {
                g_loop.remove(pit->fd);
                close_socket(pit->fd);
                pit = g_pending_conns.erase(pit);
            } else {
                ++pit;
            }
        }
    }

    g_tunnels.erase(t->fd);
    g_loop.remove(t->fd);
    // 递减用户活跃隧道计数
    if (t->user_id > 0) {
        auto uc_it = g_user_tunnel_count.find(t->user_id);
        if (uc_it != g_user_tunnel_count.end()) {
            uc_it->second--;
            if (uc_it->second <= 0) {
                g_user_tunnel_count.erase(uc_it);
            }
        }
    }
    if (t->ssl) {
        SSL_shutdown(t->ssl);
        SSL_free(t->ssl);
        t->ssl = nullptr;
    }
    close_socket(t->fd);
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Tunnel closed: IP=%s, FD=%d, user_id=%d", t->client_ip.c_str(), t->fd, t->user_id);
    delete t;
}

void closeUserConn(UserConnection* uc, bool notify_client) {
    ClientTunnel* t = uc->tunnel;
    if (t && !t->closing && t->authenticated && notify_client) {
        sendConnControl(t, MSG_CLOSE, uc->conn_id);
    }
    if (t) {
        auto& v = t->user_conns;
        v.erase(std::remove(v.begin(), v.end(), uc), v.end());
    }
    g_user_fd_to_conn.erase(uc->fd);
    g_conn_id_to_conn.erase(uc->conn_id);
    g_loop.remove(uc->fd);
    close_socket(uc->fd);
    LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "User connection closed: conn_id=%d, fd=%d, up=%llu, down=%llu",
        uc->conn_id, uc->fd, (unsigned long long)uc->bytes_up, (unsigned long long)uc->bytes_down);
    delete uc;
}

// ============================ 端口映射绑定（P0 冲突防御） ============================

void bindMappingsForTunnel(ClientTunnel* t, const std::vector<TunnelMapping>& mappings) {
    for (const auto& m : mappings) {
        // 域名共享端口由 domain_routes 管理（SNI/Host 分发），不能做独占绑定，否则会
        // 抢占域名路由导致共享端口流量全部走本地映射（路由翻转）。
        if (g_domain_shared_ports.count(m.tunnel_port) > 0) {
            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT,
                "Port %d is a domain-shared port, skip exclusive binding for tunnel FD=%d",
                m.tunnel_port, t->fd);
            continue;
        }
        // P0: 端口已被其他隧道占用 -> 拒绝绑定，防止多租户流量串流
        auto pt_it = g_port_to_tunnel.find(m.tunnel_port);
        if (pt_it != g_port_to_tunnel.end() && pt_it->second != t->fd) {
            LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT,
                "Port %d conflict: already bound to tunnel FD=%d, reject mapping for tunnel FD=%d",
                m.tunnel_port, pt_it->second, t->fd);
            continue;
        }

        auto listen_it = g_port_to_listen_fd.find(m.tunnel_port);
        if (listen_it == g_port_to_listen_fd.end()) {
            int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
            if (listen_fd < 0) {
                LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to create socket for port %d, errno=%d", m.tunnel_port, errno);
                continue;
            }
            int opt = 1;
            setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
            struct sockaddr_in addr;
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = INADDR_ANY;
            addr.sin_port = htons((uint16_t)m.tunnel_port);
            if (bind(listen_fd, (struct sockaddr*)&addr, sizeof(addr)) < 0 ||
                listen(listen_fd, MAX_CONNECTIONS) < 0) {
                LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to bind/listen port %d, errno=%d", m.tunnel_port, errno);
                close_socket(listen_fd);
                continue;
            }
            setNonBlocking(listen_fd);
            g_port_to_listen_fd[m.tunnel_port] = listen_fd;
            g_listen_fd_to_port[listen_fd] = m.tunnel_port;
            g_loop.setInterest(listen_fd, true, false);
            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Listening on dynamic port %d, FD=%d (local: %s:%d, proto: %s)",
                m.tunnel_port, listen_fd, m.local_host.c_str(), m.local_port, m.protocol.c_str());
        }

        g_port_to_tunnel[m.tunnel_port] = t->fd;
        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "  Bound tunnel port %d -> tunnel FD %d (local: %s:%d, proto: %s)",
            m.tunnel_port, t->fd, m.local_host.c_str(), m.local_port, m.protocol.c_str());
    }
}

// ============================ 域名提取（SNI / HTTP Host） ============================

// 从 TLS ClientHello 首包提取 SNI 域名
// TLS Record: type(1) + version(2) + length(2) + Handshake: type(1)+length(3) + ClientHello
// ClientHello: version(2) + random(32) + session_id_len(1) + session_id + cipher_len(2) + ciphers + comp_len(1) + comp + ext_len(2) + extensions
// SNI extension type=0x0000, data: list_len(2) + name_type(1)=0 + name_len(2) + name
std::string extractSNI(const char* data, size_t len) {
    if (len < 5) return "";
    // TLS Record
    if ((uint8_t)data[0] != 0x16) return "";  // 非 Handshake
    size_t record_len = ((uint8_t)data[3] << 8) | (uint8_t)data[4];
    if (record_len + 5 > len) return "";     // 数据不完整
    size_t pos = 5;
    // Handshake header
    if (pos + 4 > len) return "";
    if ((uint8_t)data[pos] != 0x01) return "";  // 非 ClientHello
    pos += 4;  // type(1) + length(3)
    // ClientHello version(2) + random(32)
    if (pos + 34 > len) return "";
    pos += 2 + 32;
    // session_id
    if (pos + 1 > len) return "";
    uint8_t sid_len = (uint8_t)data[pos++];
    pos += sid_len;
    // cipher_suites
    if (pos + 2 > len) return "";
    uint16_t cs_len = ((uint8_t)data[pos] << 8) | (uint8_t)data[pos + 1];
    pos += 2 + cs_len;
    // compression
    if (pos + 1 > len) return "";
    uint8_t comp_len = (uint8_t)data[pos++];
    pos += comp_len;
    // extensions
    if (pos + 2 > len) return "";
    uint16_t ext_total = ((uint8_t)data[pos] << 8) | (uint8_t)data[pos + 1];
    pos += 2;
    size_t ext_end = pos + ext_total;
    if (ext_end > len) ext_end = len;

    while (pos + 4 <= ext_end) {
        uint16_t ext_type = ((uint8_t)data[pos] << 8) | (uint8_t)data[pos + 1];
        uint16_t ext_len = ((uint8_t)data[pos + 2] << 8) | (uint8_t)data[pos + 3];
        pos += 4;
        if (pos + ext_len > ext_end) break;
        if (ext_type == 0x0000) {
            // SNI extension
            if (ext_len < 5) break;
            uint16_t list_len = ((uint8_t)data[pos] << 8) | (uint8_t)data[pos + 1];
            size_t lp = pos + 2;
            if (lp + 3 > pos + ext_len) break;
            uint8_t name_type = (uint8_t)data[lp];
            uint16_t name_len = ((uint8_t)data[lp + 1] << 8) | (uint8_t)data[lp + 2];
            if (lp + 3 + name_len > pos + ext_len) break;
            return std::string(data + lp + 3, name_len);
        }
        pos += ext_len;
    }
    return "";
}

// 从 HTTP 首包提取 Host 头
std::string extractHTTPHost(const char* data, size_t len) {
    // 搜索 "Host: " 头（不区分大小写）
    const char* host_tag = "host:";
    size_t tag_len = 5;
    for (size_t i = 0; i + tag_len + 1 < len; i++) {
#ifdef _WIN32
        if (_strnicmp(data + i, host_tag, tag_len) == 0) {
#else
        if (strncasecmp(data + i, host_tag, tag_len) == 0) {
#endif
            size_t start = i + tag_len;
            // 跳过空格和冒号后空格
            while (start < len && (data[start] == ' ' || data[start] == ':')) start++;
            size_t end = start;
            while (end < len && data[end] != '\r' && data[end] != '\n' && data[end] != ' ') end++;
            if (end > start) {
                // 去掉端口后缀（如 host:8080 -> host）
                std::string host(data + start, end - start);
                size_t colon = host.find(':');
                if (colon != std::string::npos) host = host.substr(0, colon);
                return host;
            }
        }
    }
    return "";
}

// 综合提取域名：先试 SNI，再试 HTTP Host
std::string extractDomain(const char* data, size_t len) {
    std::string sni = extractSNI(data, len);
    if (!sni.empty()) return sni;
    return extractHTTPHost(data, len);
}

// 域名路由绑定：共享端口场景，多个隧道可通过不同域名共用同一公网端口
void bindDomainRoutesForTunnel(ClientTunnel* t, const std::vector<DomainRoute>& routes) {
    for (const auto& dr : routes) {
        // 检查域名是否已被其他隧道占用
        DomainRouteKey key{dr.full_domain, dr.public_port};
        auto it = g_domain_to_tunnel.find(key);
        if (it != g_domain_to_tunnel.end() && it->second != t->fd) {
            LOG_WARN_FMT_M(MOD_SERVER_MAPPORT,
                "Domain route conflict: %s:%d already bound to tunnel FD=%d, skip for FD=%d",
                dr.full_domain.c_str(), dr.public_port, it->second, t->fd);
            continue;
        }

        // 为共享端口创建监听（如果尚未创建）
        auto listen_it = g_port_to_listen_fd.find(dr.public_port);
        if (listen_it == g_port_to_listen_fd.end()) {
            int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
            if (listen_fd < 0) {
                LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to create shared socket for port %d", dr.public_port);
                continue;
            }
            int opt = 1;
            setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
            struct sockaddr_in addr;
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = INADDR_ANY;
            addr.sin_port = htons((uint16_t)dr.public_port);
            if (bind(listen_fd, (struct sockaddr*)&addr, sizeof(addr)) < 0 ||
                listen(listen_fd, MAX_CONNECTIONS) < 0) {
                LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to bind/listen shared port %d, errno=%d", dr.public_port, errno);
                close_socket(listen_fd);
                continue;
            }
            setNonBlocking(listen_fd);
            g_port_to_listen_fd[dr.public_port] = listen_fd;
            g_listen_fd_to_port[listen_fd] = dr.public_port;
            g_loop.setInterest(listen_fd, true, false);
            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Listening on shared port %d, FD=%d (domain routing)",
                dr.public_port, listen_fd);
        }

        // 回收被其他隧道独占映射抢先占用的同端口：域名路由（共享分发）优先级高于独占映射。
        // 典型场景：隧道 A（无此域名路由）先上线，config 回退把 3336 独占绑定到 A 的本地服务；
        // 隧道 B（域名属主）随后上线注册域名路由，此时必须回收 g_port_to_tunnel，
        // 否则 pending/重连窗口内的连接会按独占映射发到 A 的本地服务（路由翻转）。
        auto pt_it = g_port_to_tunnel.find(dr.public_port);
        if (pt_it != g_port_to_tunnel.end() && pt_it->second != t->fd) {
            LOG_WARN_FMT_M(MOD_SERVER_MAPPORT,
                "Port %d was exclusively bound to tunnel FD=%d; domain route %s takes over for shared routing",
                dr.public_port, pt_it->second, dr.full_domain.c_str());
            g_port_to_tunnel.erase(pt_it);
        }

        g_domain_to_tunnel[key] = t->fd;
        g_domain_shared_ports.insert(dr.public_port);
        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "  Domain route: %s -> port %d -> tunnel FD %d (backend %s:%d)",
            dr.full_domain.c_str(), dr.public_port, t->fd, dr.backend_ip.c_str(), dr.backend_port);
    }
}

// 清理隧道关联的域名路由
void cleanupDomainRoutes(ClientTunnel* t) {
    for (const auto& dr : t->domain_routes) {
        DomainRouteKey key{dr.full_domain, dr.public_port};
        auto it = g_domain_to_tunnel.find(key);
        if (it != g_domain_to_tunnel.end() && it->second == t->fd) {
            g_domain_to_tunnel.erase(it);
            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Domain route removed: %s -> port %d",
                dr.full_domain.c_str(), dr.public_port);
        }
    }

    // 检查共享端口是否已无任何域名路由，若是则关闭监听
    std::vector<int> ports_to_check(g_domain_shared_ports.begin(), g_domain_shared_ports.end());
    for (int port : ports_to_check) {
        bool still_used = false;
        for (const auto& kv : g_domain_to_tunnel) {
            if (kv.first.public_port == port) { still_used = true; break; }
        }
        if (!still_used) {
            // 检查该端口是否也是 config.ini 中的映射端口（不能关闭）
            bool is_config_port = false;
            for (const auto& cm : g_config.mappings) {
                if (cm.public_port == port) { is_config_port = true; break; }
            }
            if (!is_config_port) {
                auto lf_it = g_port_to_listen_fd.find(port);
                if (lf_it != g_port_to_listen_fd.end()) {
                    int listen_fd = lf_it->second;
                    g_loop.remove(listen_fd);
                    close_socket(listen_fd);
                    g_port_to_listen_fd.erase(lf_it);
                    g_listen_fd_to_port.erase(listen_fd);
                    LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Closed shared port %d (no more domain routes)", port);
                }
            }
            g_domain_shared_ports.erase(port);
        }
    }
}

// ============================ 认证（P0 异步化 + P2 缓存/限速） ============================

bool isAuthBanned(const std::string& ip) {
    auto it = g_auth_failures.find(ip);
    if (it == g_auth_failures.end()) return false;
    uint64_t now = getTimestamp();
    if (it->second.banned_until > now) return true;
    return false;
}

void recordAuthFailure(const std::string& ip) {
    g_stats.auth_failures++;
    if (g_config.auth_ban_seconds <= 0) return;
    uint64_t now = getTimestamp();
    AuthFailState& st = g_auth_failures[ip];
    if (st.window_start == 0 || now - st.window_start > 60) {
        st.window_start = now;
        st.failures = 0;
    }
    st.failures++;
    if (st.failures >= g_config.auth_max_failures) {
        st.banned_until = now + (uint64_t)g_config.auth_ban_seconds;
        st.failures = 0;
        LOG_WARN_FMT_M(MOD_SERVER_AUTH, "IP %s banned for %ds after repeated auth failures",
            ip.c_str(), g_config.auth_ban_seconds);
    }
}

// 简易 JSON 字段提取：支持字符串与数值
static std::string jsonExtract(const std::string& text, const std::string& key) {
    std::string search_key = "\"" + key + "\"";
    size_t pos = text.find(search_key);
    if (pos == std::string::npos) return "";
    pos = text.find(":", pos + search_key.length());
    if (pos == std::string::npos) return "";
    pos++;
    while (pos < text.length() && (text[pos] == ' ' || text[pos] == '\t')) pos++;
    if (pos >= text.length()) return "";
    if (text[pos] == '"') {
        size_t end = text.find('"', pos + 1);
        if (end == std::string::npos) return "";
        return text.substr(pos + 1, end - pos - 1);
    }
    size_t end = pos;
    while (end < text.length() && text[end] != ',' && text[end] != '}' && text[end] != ']') end++;
    return text.substr(pos, end - pos);
}

// 带 TTL 缓存的 token 校验（线程池线程中调用）
bool verifyTokenCached(const std::string& token, TokenVerifyResult& result) {
    uint64_t now = getTimestamp();
    {
        // 主循环与认证线程共用，加锁
        std::lock_guard<std::mutex> lock(g_auth_result_mutex);
        auto it = g_token_cache.find(token);
        if (it != g_token_cache.end()) {
            if (now < it->second.expire_at) {
                result = it->second.result;
                LOG_INFO_FMT_M(MOD_SERVER_AUTH, "Token cache hit: user=%s", result.username.c_str());
                return true;
            }
            g_token_cache.erase(it);
        }
    }

    // 原 verifyTokenViaAPI 逻辑（阻塞 HTTP，运行在线程池中）
    bool api_ok = false;
    TokenVerifyResult r;
    // ---- HTTP 调用开始 ----
    {
        std::string api_host = g_config.api_server_url;
        int api_port = g_config.api_server_port;

        int sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock >= 0) {
            struct sockaddr_in addr;
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_port = htons((uint16_t)api_port);

            bool resolved = false;
#ifdef _WIN32
            unsigned long ip = inet_addr(api_host.c_str());
            if (ip != INADDR_NONE) {
                addr.sin_addr.s_addr = ip;
                resolved = true;
            } else {
                struct hostent* he = gethostbyname(api_host.c_str());
                if (he) {
                    memcpy(&addr.sin_addr, he->h_addr_list[0], he->h_length);
                    resolved = true;
                }
            }
#else
            in_addr_t ip = inet_addr(api_host.c_str());
            if (ip != INADDR_NONE) {
                addr.sin_addr.s_addr = ip;
                resolved = true;
            } else {
                struct addrinfo hints, * res = nullptr;
                memset(&hints, 0, sizeof(hints));
                hints.ai_family = AF_INET;
                hints.ai_socktype = SOCK_STREAM;
                std::string port_str = std::to_string(api_port);
                int gai_ret = getaddrinfo(api_host.c_str(), port_str.c_str(), &hints, &res);
                if (gai_ret == 0 && res != nullptr) {
                    memcpy(&addr, res->ai_addr, (socklen_t)std::min((size_t)sizeof(addr), (size_t)res->ai_addrlen));
                    freeaddrinfo(res);
                    resolved = true;
                }
            }
#endif
            if (resolved && connect(sock, (struct sockaddr*)&addr, sizeof(addr)) == 0) {
                std::string post_data = "{\"token\":\"" + token + "\"}";
                std::string request = "POST /api/tunnels/verify HTTP/1.1\r\n";
                request += "Host: " + api_host + ":" + std::to_string(api_port) + "\r\n";
                request += "Content-Type: application/json\r\n";
                request += "Content-Length: " + std::to_string(post_data.length()) + "\r\n";
                request += "x-api-key: " + g_config.api_key + "\r\n";
                request += "Connection: close\r\n\r\n";
                request += post_data;

                size_t total_sent = 0;
                bool sent_ok = true;
                while (total_sent < request.length()) {
                    int sent = send(sock, request.c_str() + total_sent, (int)(request.length() - total_sent), 0);
                    if (sent <= 0) { sent_ok = false; break; }
                    total_sent += (size_t)sent;
                }

                if (sent_ok) {
                    std::string response;
                    char buf[4096];
                    fd_set read_fds;
                    struct timeval read_tv;
                    while (true) {
                        FD_ZERO(&read_fds);
                        FD_SET(sock, &read_fds);
                        read_tv.tv_sec = 10;
                        read_tv.tv_usec = 0;
                        int ret = select(sock + 1, &read_fds, nullptr, nullptr, &read_tv);
                        if (ret <= 0) break;
                        int n = recv(sock, buf, sizeof(buf) - 1, 0);
                        if (n <= 0) break;
                        buf[n] = '\0';
                        response.append(buf, n);
                        if (response.length() > 1024 * 1024) break;
                        if (response.find("\r\n\r\n") != std::string::npos) {
                            size_t cl_pos = response.find("Content-Length:");
                            if (cl_pos == std::string::npos) cl_pos = response.find("content-length:");
                            if (cl_pos == std::string::npos) break;
                            size_t cl_end = response.find("\r\n", cl_pos);
                            if (cl_end == std::string::npos) break;
                            int content_length = atoi(response.substr(cl_pos + 15, cl_end - cl_pos - 15).c_str());
                            size_t body_start = response.find("\r\n\r\n") + 4;
                            if (response.length() - body_start >= (size_t)content_length) break;
                        }
                    }

                    size_t body_start = response.find("\r\n\r\n");
                    if (body_start != std::string::npos) {
                        std::string body = response.substr(body_start + 4);
                        std::string status_line = response.substr(0, response.find("\r\n"));
                        if (status_line.find("200") != std::string::npos) {
                            std::string valid_str = jsonExtract(body, "valid");
                            r.valid = (valid_str == "true");
                            if (r.valid) {
                                std::string user_id_str = jsonExtract(body, "user_id");
                                if (!user_id_str.empty()) r.user_id = atoi(user_id_str.c_str());
                                r.username = jsonExtract(body, "username");
                                r.message = jsonExtract(body, "message");
                                // 解析 mappings 数组
                                size_t mappings_pos = body.find("\"mappings\"");
                                if (mappings_pos != std::string::npos) {
                                    size_t arr_start = body.find('[', mappings_pos);
                                    size_t arr_end = body.find(']', arr_start);
                                    if (arr_start != std::string::npos && arr_end != std::string::npos) {
                                        std::string arr = body.substr(arr_start, arr_end - arr_start + 1);
                                        size_t pos = 1;
                                        while (pos < arr.length()) {
                                            size_t obj_start = arr.find('{', pos);
                                            if (obj_start == std::string::npos) break;
                                            size_t obj_end = arr.find('}', obj_start);
                                            if (obj_end == std::string::npos) break;
                                            std::string obj = arr.substr(obj_start, obj_end - obj_start + 1);
                                            TunnelMapping m;
                                            std::string id_str = jsonExtract(obj, "id");
                                            if (!id_str.empty()) m.mapping_id = atoi(id_str.c_str());
                                            std::string pub_str = jsonExtract(obj, "public_port");
                                            m.tunnel_port = pub_str.empty() ? 0 : atoi(pub_str.c_str());
                                            std::string loc_str = jsonExtract(obj, "local_port");
                                            m.local_port = loc_str.empty() ? 0 : atoi(loc_str.c_str());
                                            m.local_host = jsonExtract(obj, "local_host");
                                            if (m.local_host.empty()) m.local_host = "127.0.0.1";
                                            m.protocol = jsonExtract(obj, "protocol");
                                            if (m.protocol.empty()) m.protocol = "tcp";
                                            if (m.tunnel_port > 0 && m.local_port > 0) {
                                                r.mappings.push_back(m);
                                            }
                                            pos = obj_end + 1;
                                        }
                                    }
                                }
                                // 解析 domain_routes 数组（域名路由）
                                size_t dr_pos = body.find("\"domain_routes\"");
                                if (dr_pos != std::string::npos) {
                                    size_t dr_arr_start = body.find('[', dr_pos);
                                    size_t dr_arr_end = body.find(']', dr_arr_start);
                                    if (dr_arr_start != std::string::npos && dr_arr_end != std::string::npos) {
                                        std::string dr_arr = body.substr(dr_arr_start, dr_arr_end - dr_arr_start + 1);
                                        size_t dr_pos2 = 1;
                                        while (dr_pos2 < dr_arr.length()) {
                                            size_t obj_start = dr_arr.find('{', dr_pos2);
                                            if (obj_start == std::string::npos) break;
                                            size_t obj_end = dr_arr.find('}', obj_start);
                                            if (obj_end == std::string::npos) break;
                                            std::string obj = dr_arr.substr(obj_start, obj_end - obj_start + 1);
                                            DomainRoute dr;
                                            dr.full_domain = jsonExtract(obj, "full_domain");
                                            std::string pp = jsonExtract(obj, "public_port");
                                            dr.public_port = pp.empty() ? 0 : atoi(pp.c_str());
                                            dr.backend_ip = jsonExtract(obj, "backend_ip");
                                            std::string bp = jsonExtract(obj, "backend_port");
                                            dr.backend_port = bp.empty() ? 0 : atoi(bp.c_str());
                                            dr.service_protocol = jsonExtract(obj, "protocol");
                                            if (dr.service_protocol.empty()) dr.service_protocol = "tcp";
                                            std::string bl = jsonExtract(obj, "bandwidth_limit_kbps");
                                            dr.bandwidth_limit_kbps = bl.empty() ? 0 : atoi(bl.c_str());
                                            std::string mc = jsonExtract(obj, "max_connections");
                                            dr.max_connections = mc.empty() ? 0 : atoi(mc.c_str());
                                            if (!dr.full_domain.empty() && dr.public_port > 0 && dr.backend_port > 0) {
                                                r.domain_routes.push_back(dr);
                                            }
                                            dr_pos2 = obj_end + 1;
                                        }
                                        LOG_INFO_FMT_M(MOD_SERVER_AUTH, "Parsed %d domain routes from API response",
                                            (int)r.domain_routes.size());
                                    }
                                }
                                api_ok = true;
                            } else {
                                r.message = jsonExtract(body, "message");
                                api_ok = true;   // API 正常返回，只是 token 无效
                            }

                            // P2: 解析 quota 字段（用户套餐配额，用于限制资源使用）
                            if (r.valid) {
                                r.quota_plan_name = jsonExtract(body, "quota.plan_name");
                                std::string pl = jsonExtract(body, "quota.plan_level");
                                r.quota_plan_level = pl.empty() ? 0 : atoi(pl.c_str());
                                std::string mc = jsonExtract(body, "quota.max_connections");
                                r.quota_max_connections = mc.empty() ? 0 : atoi(mc.c_str());
                                std::string mt = jsonExtract(body, "quota.max_tunnels");
                                r.quota_max_tunnels = mt.empty() ? 0 : atoi(mt.c_str());
                                std::string bw = jsonExtract(body, "quota.bandwidth_limit_kbps");
                                r.quota_bandwidth_kbps = bw.empty() ? 0 : atoi(bw.c_str());
                                std::string dt = jsonExtract(body, "quota.daily_traffic_limit_mb");
                                r.quota_daily_traffic_mb = dt.empty() ? 0 : atoi(dt.c_str());
                                LOG_INFO_FMT_M(MOD_SERVER_AUTH,
                                    "Parsed quota: plan=%s, level=%d, max_conn=%d, max_tunnels=%d, bw=%dkbps, daily=%dMB",
                                    r.quota_plan_name.c_str(), r.quota_plan_level,
                                    r.quota_max_connections, r.quota_max_tunnels,
                                    r.quota_bandwidth_kbps, r.quota_daily_traffic_mb);
                            }
                        } else {
                            r.message = "API error: " + status_line;
                            api_ok = true;
                            r.valid = false;
                        }
                    }
                }
            }
            close_socket(sock);
        }
    }
    // ---- HTTP 调用结束 ----

    if (!api_ok) {
        LOG_ERROR_M(MOD_SERVER_AUTH, "Token verification API call failed");
        return false;
    }

    if (r.valid && g_config.token_cache_ttl > 0) {
        std::lock_guard<std::mutex> lock(g_auth_result_mutex);
        TokenCacheEntry entry;
        entry.result = r;
        entry.expire_at = now + (uint64_t)g_config.token_cache_ttl;
        g_token_cache[token] = entry;
    }

    result = r;
    return true;
}

void submitAsyncAuth(ClientTunnel* t, const std::string& token) {
    t->auth_in_progress = true;
    t->auth_generation++;
    int fd = t->fd;
    uint64_t gen = t->auth_generation;
    std::string tok = token;
    g_thread_pool->enqueue([fd, gen, tok]() {
        TokenVerifyResult r;
        bool ok = verifyTokenCached(tok, r);
        std::lock_guard<std::mutex> lock(g_auth_result_mutex);
        g_auth_results.push_back({ fd, gen, ok, r });
    });
}

void drainAuthResults() {
    std::deque<AuthResultMsg> results;
    {
        std::lock_guard<std::mutex> lock(g_auth_result_mutex);
        results.swap(g_auth_results);
    }
    while (!results.empty()) {
        AuthResultMsg msg = results.front();
        results.pop_front();

        auto it = g_tunnels.find(msg.fd);
        if (it == g_tunnels.end()) continue;   // 隧道已关闭
        ClientTunnel* t = it->second;
        // 代际校验：防止 fd 复用导致旧认证结果误投递到新隧道
        if (t->auth_generation != msg.generation || t->closing) continue;
        t->auth_in_progress = false;

        if (msg.ok && msg.result.valid) {
            // P2: max_tunnels 配额校验（每用户活跃隧道数上限）
            if (msg.result.user_id > 0 && msg.result.quota_max_tunnels > 0) {
                int current_count = g_user_tunnel_count[msg.result.user_id];
                if (current_count >= msg.result.quota_max_tunnels) {
                    LOG_ERROR_FMT_M(MOD_SERVER_AUTH,
                        "Max tunnels limit reached for user_id=%d (%d/%d), rejecting tunnel FD=%d",
                        msg.result.user_id, current_count, msg.result.quota_max_tunnels, t->fd);
                    sendAuthAck(t, false);
                    closeTunnel(t);
                    continue;
                }
            }
            t->authenticated = true;
            t->user_id = msg.result.user_id;
            // 存储套餐配额到隧道
            t->quota_max_connections = msg.result.quota_max_connections;
            t->quota_max_tunnels = msg.result.quota_max_tunnels;
            t->quota_bandwidth_kbps = msg.result.quota_bandwidth_kbps;
            t->quota_daily_traffic_mb = msg.result.quota_daily_traffic_mb;
            // 计入用户活跃隧道计数
            if (t->user_id > 0) {
                g_user_tunnel_count[t->user_id]++;
            }
            g_stats.auth_success++;

            // 域名路由端口集合：这些端口由 domain_routes 独占管理（SNI/Host 分发或单路由直连），
            // 绝不允许 config/API MAPPING 再做独占绑定——否则共享端口流量会被本地映射抢占，
            // 表现为"首次域名路由正常，重连/多客户端竞争后翻转为本地服务"（路由翻转）。
            std::set<int> domain_ports;
            for (const auto& dr : msg.result.domain_routes) {
                domain_ports.insert(dr.public_port);
            }

            // 合并端口映射：后端返回的（租户托管）优先，config.ini 的 MAPPING 作为回退补齐未覆盖端口。
            // 凡域名路由已占用的端口一律跳过（无论来自 API 还是 config），避免抢占共享端口。
            int api_mapping_count = 0;
            std::vector<TunnelMapping> merged;
            for (const auto& am : msg.result.mappings) {
                if (domain_ports.count(am.tunnel_port) > 0) {
                    LOG_WARN_FMT_M(MOD_SERVER_AUTH,
                        "API mapping port %d is managed by domain route, skip exclusive binding (tunnel FD=%d)",
                        am.tunnel_port, t->fd);
                    continue;
                }
                merged.push_back(am);
                api_mapping_count++;
            }
            int config_fallback_count = 0;
            for (const auto& cm : g_config.mappings) {
                if (domain_ports.count(cm.public_port) > 0) {
                    LOG_INFO_FMT_M(MOD_SERVER_AUTH,
                        "Config mapping port %d is managed by domain route, skip fallback binding (tunnel FD=%d)",
                        cm.public_port, t->fd);
                    continue;
                }
                bool covered = false;
                for (const auto& am : merged) {
                    if (am.tunnel_port == cm.public_port) { covered = true; break; }
                }
                if (covered) continue;
                TunnelMapping tm;
                tm.mapping_id = (int)merged.size();
                tm.tunnel_port = cm.public_port;
                tm.local_port = cm.local_port;
                tm.timeout = cm.timeout;
                tm.local_host = cm.local_host;
                tm.protocol = cm.protocol;
                merged.push_back(tm);
                config_fallback_count++;
            }

            t->mappings = merged;
            g_tunnel_mappings[t->fd] = merged;
            LOG_INFO_FMT_M(MOD_SERVER_AUTH,
                "Token authenticated: user=%s, user_id=%d, IP=%s, FD=%d, mappings=%d (api=%d, config_fallback=%d), domain_routes=%d, plan=%s, max_conn=%d, max_tunnels=%d, bw=%dkbps",
                msg.result.username.c_str(), msg.result.user_id, t->client_ip.c_str(), t->fd,
                (int)merged.size(), api_mapping_count, config_fallback_count,
                (int)msg.result.domain_routes.size(),
                msg.result.quota_plan_name.c_str(),
                t->quota_max_connections, t->quota_max_tunnels, t->quota_bandwidth_kbps);

            // 必须【先】绑定域名路由（共享端口），【后】绑定独占映射：
            // 这样 bindMappingsForTunnel 内的 g_domain_shared_ports 检查对本隧道的域名端口同样生效，
            // 且 bindDomainRoutesForTunnel 会回收被其他隧道抢先独占绑定的端口。
            t->domain_routes = msg.result.domain_routes;
            if (!t->domain_routes.empty()) {
                bindDomainRoutesForTunnel(t, t->domain_routes);
            }
            if (!merged.empty()) {
                bindMappingsForTunnel(t, merged);
                sendMappingConfig(t, merged);
            }
            // 处理认证完成前已到达、处于 pending 状态的用户连接（共享端口重走域名路由）
            processPendingConnections(t);
            sendAuthAck(t, true);
        } else {
            LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Token verification failed: %s, IP=%s, FD=%d",
                msg.result.message.c_str(), t->client_ip.c_str(), t->fd);
            recordAuthFailure(t->client_ip);
            sendAuthAck(t, false);
            closeTunnel(t);
        }
    }
}

// ============================ 用户连接处理 ============================

// 域名路由连接挂载：分配 conn_id、关联隧道、下发携带 backend_ip:port 的 MSG_CONNECT。
// 单路由直连与首包窥探成功两条路径共用，确保都走域名后端（而非本地映射）。
// 成功返回 true；配额不足返回 false（调用方负责关闭连接）。
bool attachDomainConnection(UserConnection* uc, ClientTunnel* t, const std::string& domain,
                            const std::string& backend_ip, int backend_port) {
    // P2: 套餐 max_connections 限制（域名路由场景）
    if (t->quota_max_connections > 0 && (int)t->user_conns.size() >= t->quota_max_connections) {
        LOG_WARN_FMT_M(MOD_SERVER_FORWARD,
            "Max connections limit reached for domain %s tunnel FD=%d (%d/%d), reject fd=%d",
            domain.c_str(), t->fd, (int)t->user_conns.size(), t->quota_max_connections, uc->fd);
        return false;
    }

    uc->domain_pending = false;
    uc->conn_id = g_next_conn_id++;
    uc->tunnel = t;
    uc->last_active = getTimestamp();
    t->user_conns.push_back(uc);
    g_conn_id_to_conn[uc->conn_id] = uc;
    g_stats.user_conns_opened++;

    LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Domain routed: fd=%d, domain=%s, port=%d -> tunnel_fd=%d, backend=%s:%d",
        uc->fd, domain.c_str(), uc->public_port, t->fd, backend_ip.c_str(), backend_port);

    // 携带 backend_ip:port：客户端直连域名后端，不再查本地映射表
    sendConnect(t, uc->conn_id, uc->public_port, backend_ip, backend_port);
    g_loop.setInterest(uc->fd, true, false);
    return true;
}

void processPendingConnections(ClientTunnel* t) {
    for (auto pit = g_pending_conns.begin(); pit != g_pending_conns.end(); ) {
        // 共享端口（域名路由）绝不允许按独占映射路由：重走完整接入逻辑
        // （单路由直连 / 多路由首包窥探）。否则认证窗口内到达的连接会被
        // g_port_to_tunnel 抢占到本地映射，且长连接（MySQL）一旦建立即永久翻转。
        if (g_domain_shared_ports.count(pit->public_port) > 0) {
            int fd = pit->fd;
            int port = pit->public_port;
            pit = g_pending_conns.erase(pit);
            LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Re-dispatch pending shared-port connection: fd=%d, port=%d", fd, port);
            handleUserConnection(fd, port);
            continue;
        }

        auto pt_it = g_port_to_tunnel.find(pit->public_port);
        if (pt_it == g_port_to_tunnel.end() || pt_it->second != t->fd) {
            ++pit;
            continue;
        }

        UserConnection* uc = new UserConnection();
        uc->fd = pit->fd;
        uc->conn_id = g_next_conn_id++;
        uc->public_port = pit->public_port;
        uc->last_active = getTimestamp();
        uc->tunnel = t;
        t->user_conns.push_back(uc);
        g_user_fd_to_conn[uc->fd] = uc;
        g_conn_id_to_conn[uc->conn_id] = uc;
        g_loop.setInterest(uc->fd, true, false);

        LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "New user connection: user_fd=%d, conn_id=%d, public_port=%d, tunnel_fd=%d",
            uc->fd, uc->conn_id, uc->public_port, t->fd);

        sendConnect(t, uc->conn_id, uc->public_port);
        pit = g_pending_conns.erase(pit);
    }
}

void handleUserConnection(int user_fd, int public_port) {
    if ((int)g_user_fd_to_conn.size() + (int)g_pending_conns.size() >= MAX_USER_CONNS) {
        LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "User conn limit reached (%d), rejecting fd=%d", MAX_USER_CONNS, user_fd);
        close_socket(user_fd);
        return;
    }

    // 域名路由：共享端口（有 domain_routes）始终按域名分发，优先于独占映射。
    // 注意：共享端口不可再被 config/动态 MAPPING 独占绑定（bindMappingsForTunnel 已跳过）。
    bool is_shared_port = (g_domain_shared_ports.count(public_port) > 0);
    auto pt_it = g_port_to_tunnel.find(public_port);

    if (is_shared_port) {
        // 收集该端口上的全部域名路由
        std::vector<const DomainRouteKey*> route_keys;
        for (const auto& kv : g_domain_to_tunnel) {
            if (kv.first.public_port == public_port) route_keys.push_back(&kv.first);
        }

        if (route_keys.size() >= 2) {
            // 多租户共享端口：必须窥探首包提取 SNI/Host 才能区分目标（HTTP/HTTPS）
            UserConnection* uc = new UserConnection();
            uc->fd = user_fd;
            uc->conn_id = 0;  // 域名确定后再分配
            uc->public_port = public_port;
            uc->last_active = getTimestamp();
            uc->domain_pending = true;
            g_user_fd_to_conn[user_fd] = uc;
            g_loop.setInterest(user_fd, true, false);
            LOG_INFO_FMT_M(MOD_SERVER_FORWARD,
                "Shared port connection waiting for domain: fd=%d, port=%d, routes=%d",
                user_fd, public_port, (int)route_keys.size());
            return;
        }

        if (route_keys.size() == 1) {
            // 唯一域名路由：目标唯一，无需窥探首包，直接路由。
            // 关键：MySQL/SSH/Redis 等协议由【服务端先发】握手包（如 MySQL greeting），
            // 客户端在收到 greeting 前不会发送任何数据——等待首包提取域名会死锁，
            // 表现为连接一直挂起或翻落到本地映射。单路由时直接下发 MSG_CONNECT(backend)。
            const DomainRouteKey* key = route_keys[0];
            auto drt_it = g_tunnels.find(g_domain_to_tunnel[*key]);
            if (drt_it != g_tunnels.end() && !drt_it->second->closing && drt_it->second->authenticated) {
                ClientTunnel* t = drt_it->second;
                std::string backend_ip;
                int backend_port = 0;
                for (const auto& dr : t->domain_routes) {
                    if (dr.public_port == public_port && dr.full_domain == key->domain) {
                        backend_ip = dr.backend_ip;
                        backend_port = dr.backend_port;
                        break;
                    }
                }
                if (!backend_ip.empty() && backend_port > 0) {
                    UserConnection* uc = new UserConnection();
                    uc->fd = user_fd;
                    uc->public_port = public_port;
                    uc->last_active = getTimestamp();
                    g_user_fd_to_conn[user_fd] = uc;
                    if (attachDomainConnection(uc, t, key->domain, backend_ip, backend_port)) {
                        return;
                    }
                    // 配额不足：attach 失败，清理
                    g_user_fd_to_conn.erase(user_fd);
                    delete uc;
                    close_socket(user_fd);
                    return;
                }
            }
            // 属主隧道未就绪：落入下方 pending，认证完成后 processPendingConnections 重走域名路由
        }

        // 路由表瞬时为空或属主隧道未认证：挂起（绝不能按 g_port_to_tunnel 独占映射路由）
        if (g_pending_conns.size() >= MAX_PENDING_CONNS) {
            close_socket(user_fd);
            return;
        }
        g_pending_conns.push_back({ user_fd, public_port, getTimestamp() });
        g_loop.setInterest(user_fd, true, false);
        LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Shared port connection pending (owner tunnel not ready): fd=%d, port=%d",
            user_fd, public_port);
        return;
    }

    if (pt_it == g_port_to_tunnel.end()) {
        // 隧道尚未就绪，挂起等待认证完成
        if (g_pending_conns.size() >= MAX_PENDING_CONNS) {
            close_socket(user_fd);
            return;
        }
        g_pending_conns.push_back({ user_fd, public_port, getTimestamp() });
        g_loop.setInterest(user_fd, true, false);
        return;
    }

    int tunnel_fd = pt_it->second;
    auto t_it = g_tunnels.find(tunnel_fd);
    if (t_it == g_tunnels.end()) {
        close_socket(user_fd);
        return;
    }
    ClientTunnel* t = t_it->second;

    if (!t->authenticated) {
        if (g_pending_conns.size() >= MAX_PENDING_CONNS) {
            close_socket(user_fd);
            return;
        }
        g_pending_conns.push_back({ user_fd, public_port, getTimestamp() });
        g_loop.setInterest(user_fd, true, false);
        return;
    }

    if ((int)g_user_fd_to_conn.size() >= MAX_USER_CONNS) {
        close_socket(user_fd);
        return;
    }

    // P2: 套餐 max_connections 限制（该隧道的并发连接数上限）
    if (t->quota_max_connections > 0 && (int)t->user_conns.size() >= t->quota_max_connections) {
        LOG_WARN_FMT_M(MOD_SERVER_FORWARD,
            "Max connections limit reached for tunnel FD=%d (%d/%d), rejecting user_fd=%d",
            t->fd, (int)t->user_conns.size(), t->quota_max_connections, user_fd);
        close_socket(user_fd);
        return;
    }

    UserConnection* uc = new UserConnection();
    uc->fd = user_fd;
    uc->conn_id = g_next_conn_id++;
    uc->public_port = public_port;
    uc->last_active = getTimestamp();
    uc->tunnel = t;
    t->user_conns.push_back(uc);
    g_user_fd_to_conn[user_fd] = uc;
    g_conn_id_to_conn[uc->conn_id] = uc;
    g_loop.setInterest(user_fd, true, false);
    g_stats.user_conns_opened++;

    LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "New user connection: user_fd=%d, conn_id=%d, public_port=%d, tunnel_fd=%d",
        user_fd, uc->conn_id, public_port, tunnel_fd);

    sendConnect(t, uc->conn_id, public_port);
}

// ============================ Tunnel 读事件 ============================

void handleAuthMessage(ClientTunnel* t, const std::string& payload) {
    if (t->authenticated) {
        LOG_WARN_M(MOD_SERVER_AUTH, "Duplicate auth from authenticated tunnel, ignored");
        return;
    }

    // P0: 认证失败 IP 限速
    if (isAuthBanned(t->client_ip)) {
        LOG_WARN_FMT_M(MOD_SERVER_AUTH, "Auth rejected: IP %s is banned", t->client_ip.c_str());
        sendAuthAck(t, false);
        closeTunnel(t);
        return;
    }

    if (g_config.use_token_auth) {
        if (g_config.api_key.empty()) {
            LOG_ERROR_M(MOD_SERVER_AUTH, "API key not configured for token auth");
            sendAuthAck(t, false);
            closeTunnel(t);
            return;
        }
        // P0: 异步认证，不阻塞主循环；认证期间挂起 auth 超时
        submitAsyncAuth(t, payload);
    } else {
        if (payload == g_config.password) {
            t->authenticated = true;
            g_stats.auth_success++;
            LOG_INFO_FMT_M(MOD_SERVER_AUTH, "Client authenticated: IP=%s, FD=%d", t->client_ip.c_str(), t->fd);

            std::vector<TunnelMapping> tunnel_mappings;
            int mapping_id = 0;
            for (const auto& m : g_config.mappings) {
                TunnelMapping tm;
                tm.mapping_id = mapping_id++;
                tm.tunnel_port = m.public_port;
                tm.local_port = m.local_port;
                tm.timeout = m.timeout;
                tm.local_host = m.local_host;
                tm.protocol = m.protocol;
                tunnel_mappings.push_back(tm);
            }
            t->mappings = tunnel_mappings;
            g_tunnel_mappings[t->fd] = tunnel_mappings;
            bindMappingsForTunnel(t, tunnel_mappings);
            if (!tunnel_mappings.empty()) {
                sendMappingConfig(t, tunnel_mappings);
            }
            processPendingConnections(t);
            sendAuthAck(t, true);
        } else {
            LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Authentication failed: IP=%s, FD=%d", t->client_ip.c_str(), t->fd);
            recordAuthFailure(t->client_ip);
            sendAuthAck(t, false);
            closeTunnel(t);
        }
    }
}

void handleTunnelMessage(ClientTunnel* t, uint16_t type, const std::string& payload) {
    switch (type) {
        case MSG_AUTH:
            handleAuthMessage(t, payload);
            break;

        case MSG_HEARTBEAT:
            t->last_heartbeat = getTimestamp();
            sendHeartbeatAck(t);
            break;

        case MSG_CONNECT:
            // 客户端发起的连接请求（保留协议兼容），仅记录
            LOG_DEBUG_M(MOD_SERVER_FORWARD, "Client connect request received");
            break;

        case MSG_CONNECT_ACK: {
            if (payload.size() < 5) break;
            bool success = (unsigned char)payload[0] == 1;
            uint32_t conn_id = ntohl(*(uint32_t*)(payload.c_str() + 1));
            LOG_INFO_FMT_M(MOD_SERVER_FORWARD, "Connect ack: conn_id=%d, success=%s",
                (int)conn_id, success ? "true" : "false");
            break;
        }

        case MSG_DATA: {
            if (payload.size() < 4) break;
            uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
            size_t data_len = payload.size() - 4;

            auto uc_it = g_conn_id_to_conn.find((int)conn_id);
            if (uc_it == g_conn_id_to_conn.end()) {
                LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Data for unknown conn_id=%u (%zu bytes dropped)", conn_id, data_len);
                break;
            }
            UserConnection* uc = uc_it->second;
            if (uc->tunnel != t || uc->closing) break;

            // P1 背压：user 消费慢 -> 通知客户端暂停读本地服务
            if (!uc->sent_down_pause && uc->send_buffer.size() + data_len >= g_config.send_watermark / 2) {
                uc->sent_down_pause = true;
                sendConnControl(t, MSG_PAUSE, uc->conn_id);
                LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Backpressure PAUSE sent: conn_id=%d, buffered=%zu",
                    uc->conn_id, uc->send_buffer.size());
            }

            uc->send_buffer.append(payload.data() + 4, data_len);
            uc->last_active = getTimestamp();
            uc->bytes_down += data_len;
            t->bytes_down += data_len;
            g_stats.bytes_down += data_len;
            updateUserInterest(uc);   // 启用写
            break;
        }

        case MSG_CLOSE: {
            if (payload.size() < 4) break;
            uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
            auto uc_it = g_conn_id_to_conn.find((int)conn_id);
            if (uc_it != g_conn_id_to_conn.end() && uc_it->second->tunnel == t) {
                UserConnection* uc = uc_it->second;
                uc->closing = true;
                updateUserInterest(uc);   // 停读，排空 send_buffer 后关闭
            }
            break;
        }

        // P1 背压：客户端本地服务消费慢 -> 暂停读取对应用户连接
        case MSG_PAUSE: {
            if (payload.size() < 4) break;
            uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
            auto uc_it = g_conn_id_to_conn.find((int)conn_id);
            if (uc_it != g_conn_id_to_conn.end() && uc_it->second->tunnel == t) {
                UserConnection* uc = uc_it->second;
                uc->upstream_paused = true;
                updateUserInterest(uc);
                LOG_DEBUG_FMT_M(MOD_SERVER_FORWARD, "Upstream paused by client: conn_id=%d", (int)conn_id);
            }
            break;
        }

        case MSG_RESUME: {
            if (payload.size() < 4) break;
            uint32_t conn_id = ntohl(*(uint32_t*)payload.c_str());
            auto uc_it = g_conn_id_to_conn.find((int)conn_id);
            if (uc_it != g_conn_id_to_conn.end() && uc_it->second->tunnel == t) {
                UserConnection* uc = uc_it->second;
                uc->upstream_paused = false;
                updateUserInterest(uc);
                LOG_DEBUG_FMT_M(MOD_SERVER_FORWARD, "Upstream resumed by client: conn_id=%d", (int)conn_id);
            }
            break;
        }

        default:
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Unknown message type: %d", type);
            break;
    }
}

void onTunnelReadable(ClientTunnel* t) {
    // SSL 握手阶段
    if (!t->ssl_connected) {
        int ret = SSL_accept(t->ssl);
        if (ret == 1) {
            t->ssl_connected = true;
            LOG_INFO_FMT_M(MOD_SERVER_SSL, "SSL handshake completed: IP=%s, FD=%d", t->client_ip.c_str(), t->fd);
            updateTunnelInterest(t);
        } else {
            int err = SSL_get_error(t->ssl, ret);
            if (err == SSL_ERROR_WANT_WRITE) {
                g_loop.setInterest(t->fd, true, true);
            } else if (err == SSL_ERROR_WANT_READ) {
                // 关键：LT 模式下必须关闭写关注，否则 socket 可写会持续触发事件造成忙轮询
                g_loop.setInterest(t->fd, true, false);
            } else {
                LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL accept failed: IP=%s, FD=%d, error=%d",
                    t->client_ip.c_str(), t->fd, err);
                closeTunnel(t);
            }
        }
        return;
    }

    if (t->closing) return;

    if (!sslReadAll(t->ssl, t->recv_buffer)) {
        closeTunnel(t);
        return;
    }

    // 协议解析
    while (!t->closing && t->recv_buffer.size() >= MSG_HEADER_SIZE) {
        uint16_t type = ntohs(*(uint16_t*)t->recv_buffer.c_str());
        uint32_t len = ntohl(*(uint32_t*)(t->recv_buffer.c_str() + 2));

        // P0: 统一消息上限校验，超限断开隧道（而不是缓冲失控）
        if (len > MAX_MESSAGE_LEN) {
            LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Invalid message length %u from tunnel FD=%d, closing", len, t->fd);
            closeTunnel(t);
            return;
        }

        if (t->recv_buffer.size() < MSG_HEADER_SIZE + len) break;

        std::string payload = t->recv_buffer.substr(MSG_HEADER_SIZE, len);
        t->recv_buffer.consume(MSG_HEADER_SIZE + len);
        handleTunnelMessage(t, type, payload);
    }
}

// ============================ Tunnel 写事件 ============================

void onTunnelWritable(ClientTunnel* t) {
    if (!t->ssl_connected) {
        int ret = SSL_accept(t->ssl);
        if (ret == 1) {
            t->ssl_connected = true;
            LOG_INFO_FMT_M(MOD_SERVER_SSL, "SSL handshake completed (write): IP=%s, FD=%d", t->client_ip.c_str(), t->fd);
            updateTunnelInterest(t);
        } else {
            int err = SSL_get_error(t->ssl, ret);
            if (err == SSL_ERROR_WANT_READ) {
                // LT：等下一次可读再继续握手
                g_loop.setInterest(t->fd, true, false);
            } else if (err == SSL_ERROR_WANT_WRITE) {
                g_loop.setInterest(t->fd, true, true);
            } else {
                LOG_ERROR_FMT_M(MOD_SERVER_SSL, "SSL accept failed (write): IP=%s, FD=%d, error=%d",
                    t->client_ip.c_str(), t->fd, err);
                closeTunnel(t);
            }
        }
        return;
    }

    if (t->closing) return;

    // 控制消息优先发送（心跳/ACK 不被数据饿死）
    int r1 = flushBufferToSSL(t->ssl, t->ctrl_buffer, 0);
    if (r1 < 0) {
        closeTunnel(t);
        return;
    }
    int r2 = 1;
    if (r1 == 1 && !t->data_buffer.empty()) {
        // P2 带宽限速：以令牌桶约束数据发送
        size_t budget = takeBudget(t, t->data_buffer.size());
        if (budget > 0) {
            r2 = flushBufferToSSL(t->ssl, t->data_buffer, budget);
        }
    }

    if (r2 < 0) {
        closeTunnel(t);
        return;
    }

    // P1 背压恢复：data_buffer 降到低水位以下 -> 恢复读取 user fd
    if (t->reads_paused && t->data_buffer.size() < g_config.send_watermark / 2) {
        t->reads_paused = false;
        LOG_INFO_M(MOD_SERVER_FORWARD, "Tunnel data buffer drained, resuming user reads");
        for (UserConnection* uc : t->user_conns) {
            updateUserInterest(uc);
        }
    }

    if (t->rate_limited) {
        // 限速期间关闭写关注，避免 LT 忙轮询；由 cleanup 周期恢复
        g_loop.setInterest(t->fd, true, false);
    } else {
        updateTunnelInterest(t);
    }
}

// ============================ User 读事件 ============================

void onUserReadable(int user_fd) {
    auto it = g_user_fd_to_conn.find(user_fd);
    if (it == g_user_fd_to_conn.end()) return;   // 等待隧道就绪的连接：数据留在内核缓冲
    UserConnection* uc = it->second;

    // 域名路由：共享端口首包窥探，提取域名后确定目标隧道
    if (uc->domain_pending) {
        char peek_buf[4096];
        int ret = recv(user_fd, peek_buf, sizeof(peek_buf), 0);
        if (ret <= 0) {
            if (ret == 0 || !wouldBlock()) {
                g_user_fd_to_conn.erase(user_fd);
                g_loop.remove(user_fd);
                close_socket(user_fd);
                delete uc;
            }
            return;
        }

        std::string domain = extractDomain(peek_buf, (size_t)ret);
        if (domain.empty()) {
            // 无法提取域名，关闭连接
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Cannot extract domain from first packet, fd=%d, port=%d", user_fd, uc->public_port);
            g_user_fd_to_conn.erase(user_fd);
            g_loop.remove(user_fd);
            close_socket(user_fd);
            delete uc;
            return;
        }

        // 查找域名路由
        DomainRouteKey key{domain, uc->public_port};
        auto dr_it = g_domain_to_tunnel.find(key);
        if (dr_it == g_domain_to_tunnel.end()) {
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "No domain route for %s:%d, closing fd=%d",
                domain.c_str(), uc->public_port, user_fd);
            g_user_fd_to_conn.erase(user_fd);
            g_loop.remove(user_fd);
            close_socket(user_fd);
            delete uc;
            return;
        }

        int tunnel_fd = dr_it->second;
        auto t_it = g_tunnels.find(tunnel_fd);
        if (t_it == g_tunnels.end() || !t_it->second->authenticated) {
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Tunnel not ready for domain %s, fd=%d", domain.c_str(), user_fd);
            g_user_fd_to_conn.erase(user_fd);
            g_loop.remove(user_fd);
            close_socket(user_fd);
            delete uc;
            return;
        }
        ClientTunnel* t = t_it->second;

        // 查找对应的 DomainRoute 获取 backend_ip:port
        std::string backend_ip;
        int backend_port = 0;
        for (const auto& dr : t->domain_routes) {
            if (dr.full_domain == domain && dr.public_port == uc->public_port) {
                backend_ip = dr.backend_ip;
                backend_port = dr.backend_port;
                break;
            }
        }
        if (backend_ip.empty() || backend_port <= 0) {
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Domain route %s:%d has no valid backend, closing fd=%d",
                domain.c_str(), uc->public_port, user_fd);
            g_user_fd_to_conn.erase(user_fd);
            g_loop.remove(user_fd);
            close_socket(user_fd);
            delete uc;
            return;
        }

        // 暂存首包，挂载连接（attachDomainConnection 统一做配额检查、分配 conn_id、
        // 下发携带 backend_ip:port 的 MSG_CONNECT，确保走域名后端而非本地映射）
        uc->peek_buffer.assign(peek_buf, (size_t)ret);  // 暂存首包数据
        if (!attachDomainConnection(uc, t, domain, backend_ip, backend_port)) {
            g_user_fd_to_conn.erase(user_fd);
            g_loop.remove(user_fd);
            close_socket(user_fd);
            delete uc;
            return;
        }

        // 首包数据立即转发到客户端隧道（MSG_CONNECT 在 ctrl 队列优先发送，客户端先收 CONNECT 再收 DATA）
        std::string msg;
        uint32_t conn_id_be = htonl((uint32_t)uc->conn_id);
        msg.append((const char*)&conn_id_be, 4);
        msg.append(uc->peek_buffer);
        tunnelSend(t, MSG_DATA, msg, false);
        uc->peek_buffer.clear();
        return;
    }

    if (uc->closing || uc->upstream_paused) return;
    ClientTunnel* t = uc->tunnel;
    if (!t || t->closing || !t->authenticated) return;

    // 单次事件读取上限，保证多连接公平调度
    size_t pass_cap = (size_t)g_config.buf_size;
    std::string stage;
    stage.reserve(pass_cap < 65536 ? 65536 : pass_cap);
    char buf[65536];
    size_t total = 0;
    bool peer_closed = false;

    while (total < pass_cap) {
        size_t want = pass_cap - total;
        if (want > sizeof(buf)) want = sizeof(buf);
        int ret = recv(user_fd, buf, (int)want, 0);
        if (ret > 0) {
            stage.append(buf, (size_t)ret);
            total += (size_t)ret;
            continue;
        }
        if (ret == 0 || !wouldBlock()) {
            peer_closed = true;
        }
        break;
    }

    if (total > 0) {
        uc->last_active = getTimestamp();
        uc->bytes_up += total;
        t->bytes_up += total;
        g_stats.bytes_up += total;

        // 协议错配诊断：独占端口为纯 TCP 透传。若首包是 TLS ClientHello（0x16），
        // 说明用 https:// 访问了明文 HTTP 服务端口，会导致本地 HTTP 服务回 400、
        // 浏览器握手失败并疯狂重连（up 为 ClientHello，down 仅几十字节错误响应）。
        if (!uc->tls_mismatch_warned && !stage.empty() &&
            (uint8_t)stage[0] == 0x16) {
            uc->tls_mismatch_warned = true;
            LOG_ERROR_FMT_M(MOD_SERVER_FORWARD,
                "TLS handshake received on port %d (conn_id=%d): client uses https:// but tunnel forwards raw TCP to a plain HTTP backend. "
                "Access via http://<host>:%d/ instead, or map an HTTPS backend for SNI domain routing.",
                uc->public_port, uc->conn_id, uc->public_port);
        }

        // 封装为单条 MSG_DATA（header 4 字节 conn_id + 数据）
        std::string msg;
        msg.reserve(4 + total);
        uint32_t conn_id_be = htonl((uint32_t)uc->conn_id);
        msg.append((const char*)&conn_id_be, 4);
        msg.append(stage);
        tunnelSend(t, MSG_DATA, msg, false);

        // P1 背压：tunnel data 缓冲高水位 -> 暂停该隧道全部 user 读
        if (!t->reads_paused && t->data_buffer.size() >= g_config.send_watermark) {
            t->reads_paused = true;
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Tunnel data buffer high water (%zu), pausing user reads, tunnel_fd=%d",
                t->data_buffer.size(), t->fd);
            for (UserConnection* u : t->user_conns) {
                updateUserInterest(u);
            }
        }
    }

    if (peer_closed) {
        uc->closing = true;
        updateUserInterest(uc);   // 排空 send_buffer 后由写路径关闭
        if (uc->send_buffer.empty()) {
            closeUserConn(uc, true);
        }
    }
}

// ============================ User 写事件 ============================

void onUserWritable(int user_fd) {
    auto it = g_user_fd_to_conn.find(user_fd);
    if (it == g_user_fd_to_conn.end()) return;
    UserConnection* uc = it->second;
    ClientTunnel* t = uc->tunnel;

    int total_sent = 0;
    while (!uc->send_buffer.empty()) {
        size_t chunk = uc->send_buffer.size();
        if (chunk > 65536) chunk = 65536;
        int ret = send(user_fd, uc->send_buffer.c_str(), (int)chunk, 0);
        if (ret > 0) {
            uc->send_buffer.consume((size_t)ret);
            uc->last_active = getTimestamp();
            total_sent += ret;
            continue;
        }
        if (ret == 0 || !wouldBlock()) {
            // 发送失败，立即关闭
            closeUserConn(uc, true);
            return;
        }
        break;   // EAGAIN，等下一次可写
    }

    // P1 背压恢复：user 排空 -> 通知客户端恢复读取本地服务
    if (uc->sent_down_pause && uc->send_buffer.size() < g_config.send_watermark / 4) {
        uc->sent_down_pause = false;
        if (t && !t->closing) {
            sendConnControl(t, MSG_RESUME, uc->conn_id);
            LOG_DEBUG_FMT_M(MOD_SERVER_FORWARD, "Backpressure RESUME sent: conn_id=%d", uc->conn_id);
        }
    }

    if (uc->closing && uc->send_buffer.empty()) {
        closeUserConn(uc, true);
        return;
    }

    updateUserInterest(uc);   // 缓冲空则关闭写关注
}

// ============================ 周期清理与统计（P2） ============================

void cleanupConnections() {
    uint64_t now = getTimestamp();

    std::vector<int> tunnels_to_close;
    for (auto& kv : g_tunnels) {
        ClientTunnel* t = kv.second;
        if (t->closing) continue;

        if (!t->ssl_connected && now - t->connect_time > HANDSHAKE_TIMEOUT) {
            LOG_ERROR_FMT_M(MOD_SERVER_SSL, "Handshake timeout: IP=%s, FD=%d", t->client_ip.c_str(), t->fd);
            tunnels_to_close.push_back(t->fd);
            continue;
        }

        // P0: 认证超时仅在无进行中的异步认证时生效
        if (!t->authenticated && !t->auth_in_progress && t->ssl_connected &&
            now - t->connect_time > (uint64_t)g_config.auth_timeout) {
            LOG_ERROR_FMT_M(MOD_SERVER_AUTH, "Auth timeout: IP=%s, FD=%d, timeout=%ds",
                t->client_ip.c_str(), t->fd, g_config.auth_timeout);
            tunnels_to_close.push_back(t->fd);
            continue;
        }

        if (t->authenticated && now - t->last_heartbeat > (uint64_t)g_config.heartbeat_timeout) {
            LOG_ERROR_FMT_M(MOD_SERVER_HEARTBEAT, "Heartbeat timeout: IP=%s, FD=%d, last=%llu, timeout=%ds",
                t->client_ip.c_str(), t->fd, (unsigned long long)t->last_heartbeat, g_config.heartbeat_timeout);
            tunnels_to_close.push_back(t->fd);
            continue;
        }

        // 限速恢复（1 秒粒度）
        if (t->rate_limited) {
            t->rate_limited = false;
            if (!t->ctrl_buffer.empty() || !t->data_buffer.empty()) {
                updateTunnelInterest(t);
            }
        }

        // 用户连接空闲超时：优先使用映射配置；HTTP 长响应默认允许 1 小时无流量
        for (UserConnection* uc : t->user_conns) {
            uint64_t timeout = 300;
            bool mapping_found = false;
            for (const auto& m : t->mappings) {
                if (m.tunnel_port == uc->public_port) {
                    timeout = m.timeout > 0 ? (uint64_t)m.timeout :
                        ((m.protocol == "http" || m.protocol == "https") ? HTTP_IDLE_TIMEOUT : 300);
                    mapping_found = true;
                    break;
                }
            }
            if (!mapping_found) {
                for (const auto& route : t->domain_routes) {
                    if (route.public_port == uc->public_port) {
                        if (route.service_protocol == "http" || route.service_protocol == "https") {
                            timeout = HTTP_IDLE_TIMEOUT;
                        }
                        break;
                    }
                }
            }
            if (now - uc->last_active > timeout) {
                uc->closing = true;
                updateUserInterest(uc);   // 排空 send_buffer 后关闭
            }
            // PAUSE 恢复兜底（写路径以外的情况）
            if (uc->sent_down_pause && uc->send_buffer.size() < g_config.send_watermark / 4) {
                uc->sent_down_pause = false;
                sendConnControl(t, MSG_RESUME, uc->conn_id);
            }
        }
    }
    for (int fd : tunnels_to_close) {
        auto it = g_tunnels.find(fd);
        if (it != g_tunnels.end()) closeTunnel(it->second);
    }

    // 关闭已标记 closing 且缓冲为空的用户连接
    std::vector<UserConnection*> to_close;
    for (auto& kv : g_user_fd_to_conn) {
        UserConnection* uc = kv.second;
        if (uc->closing && uc->send_buffer.empty()) {
            to_close.push_back(uc);
        }
    }
    for (UserConnection* uc : to_close) {
        closeUserConn(uc, true);
    }

    // 等待认证的连接超时
    for (auto pit = g_pending_conns.begin(); pit != g_pending_conns.end(); ) {
        if (now - pit->accepted_at > PENDING_CONN_TIMEOUT) {
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Pending connection timeout: fd=%d, port=%d", pit->fd, pit->public_port);
            g_loop.remove(pit->fd);
            close_socket(pit->fd);
            pit = g_pending_conns.erase(pit);
        } else {
            ++pit;
        }
    }

    // 域名窥探连接超时：多路由共享端口上对端迟迟不发首包（如 MySQL 等服务端先发协议
    // 误入多路由端口、对端挂死），及时回收 fd 避免泄漏。单路由端口已在接入时直连，不会进入此状态。
    for (auto uit = g_user_fd_to_conn.begin(); uit != g_user_fd_to_conn.end(); ) {
        UserConnection* uc = uit->second;
        if (uc->domain_pending && now - uc->last_active > (uint64_t)PENDING_CONN_TIMEOUT) {
            LOG_WARN_FMT_M(MOD_SERVER_FORWARD, "Domain-pending connection timeout (no first packet): fd=%d, port=%d",
                uc->fd, uc->public_port);
            g_loop.remove(uc->fd);
            close_socket(uc->fd);
            delete uc;
            uit = g_user_fd_to_conn.erase(uit);
        } else {
            ++uit;
        }
    }

    // 认证失败记录清理
    for (auto it = g_auth_failures.begin(); it != g_auth_failures.end(); ) {
        if (it->second.banned_until != 0 && it->second.banned_until <= now &&
            now - it->second.window_start > 120) {
            it = g_auth_failures.erase(it);
        } else {
            ++it;
        }
    }
}

void logStats() {
    uint64_t up_delta = g_stats.bytes_up - g_last_stats_bytes_up;
    uint64_t down_delta = g_stats.bytes_down - g_last_stats_bytes_down;
    g_last_stats_bytes_up = g_stats.bytes_up;
    g_last_stats_bytes_down = g_stats.bytes_down;

    LOG_INFO_FMT_M(MOD_SERVER_MAIN,
        "[Stats] tunnels=%d user_conns=%d pending=%d throughput(up=%.1f KB/s, down=%.1f KB/s) total(up=%.1f MB, down=%.1f MB) auth(ok=%llu fail=%llu) opened(t=%llu c=%llu)",
        (int)g_tunnels.size(), (int)g_user_fd_to_conn.size(), (int)g_pending_conns.size(),
        up_delta / 1024.0 / g_config.stats_interval,
        down_delta / 1024.0 / g_config.stats_interval,
        g_stats.bytes_up / 1024.0 / 1024.0,
        g_stats.bytes_down / 1024.0 / 1024.0,
        (unsigned long long)g_stats.auth_success, (unsigned long long)g_stats.auth_failures,
        (unsigned long long)g_stats.tunnels_opened, (unsigned long long)g_stats.user_conns_opened);

    // Token 缓存过期清理
    if (g_config.token_cache_ttl > 0) {
        uint64_t now = getTimestamp();
        std::lock_guard<std::mutex> lock(g_auth_result_mutex);
        for (auto it = g_token_cache.begin(); it != g_token_cache.end(); ) {
            if (now >= it->second.expire_at) it = g_token_cache.erase(it);
            else ++it;
        }
    }
}

// ============================ 信号处理 ============================

void shutdownHandler(int sig) {
    (void)sig;
    g_running.store(false);
}

void crashHandler(int sig_num) {
    LOG_ERROR_FMT_M(MOD_SERVER_MAIN, "CRASH! Signal %d received. Stack trace:", sig_num);
#ifndef _WIN32
    void* array[50];
    int size = backtrace(array, 50);
    char** strings = backtrace_symbols(array, size);
    for (int i = 0; i < size; i++) {
        LOG_ERROR_FMT_M(MOD_SERVER_MAIN, "  [%d] %s", i, strings[i]);
    }
    if (strings) free(strings);
#endif
    if (g_logger) {
        g_logger->error(MOD_SERVER_MAIN, "Server crashed, cleaning up...");
        g_logger->close();
    }
    std::signal(sig_num, SIG_DFL);
    std::raise(sig_num);
}

// ============================ 监听与接入 ============================

int createListenSocket(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
#ifdef _WIN32
        LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to create socket for port %d, wsaerr=%d", port, WSAGetLastError());
#else
        LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to create socket for port %d, errno=%d", port, errno);
#endif
        return -1;
    }

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);

    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
#ifdef _WIN32
        LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to bind to port %d, wsaerr=%d", port, WSAGetLastError());
#else
        LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to bind to port %d, errno=%d", port, errno);
#endif
        close_socket(fd);
        return -1;
    }

    if (listen(fd, MAX_CONNECTIONS) < 0) {
#ifdef _WIN32
        LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to listen on port %d, wsaerr=%d", port, WSAGetLastError());
#else
        LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to listen on port %d, errno=%d", port, errno);
#endif
        close_socket(fd);
        return -1;
    }

    setNonBlocking(fd);
    return fd;
}

void doAcceptControl() {
    while (true) {
        struct sockaddr_in client_addr;
#ifdef _WIN32
        int addr_len = sizeof(client_addr);
#else
        socklen_t addr_len = sizeof(client_addr);
#endif
        int client_fd = accept(g_ctrl_fd, (struct sockaddr*)&client_addr, &addr_len);
        if (client_fd < 0) {
            if (!wouldBlock()) {
                LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "Accept error for control port, errno=%d", errno);
            }
            break;
        }
        setNonBlocking(client_fd);
        setSocketOptions(client_fd);

        std::string ip_str = inet_ntoa(client_addr.sin_addr);

        // 同一 IP 的旧隧道若仍然存在（断线重连场景），先关闭旧隧道释放端口映射，
        // 否则新隧道认证后绑定端口会冲突被拒，形成"认证→冲突→断开→重连"死循环
        for (auto& kv : g_tunnels) {
            ClientTunnel* old = kv.second;
            if (old->client_ip == ip_str && !old->closing) {
                LOG_INFO_FMT_M(MOD_SERVER_MAIN,
                    "Replacing existing tunnel for IP=%s (old FD=%d -> new FD=%d)",
                    ip_str.c_str(), old->fd, client_fd);
                closeTunnel(old);
                break;
            }
        }

        ClientTunnel* t = new ClientTunnel();
        t->fd = client_fd;
        t->ssl = SSL_new(g_ssl_ctx_global);
        SSL_set_fd(t->ssl, client_fd);
        t->client_ip = ip_str;
        t->connect_time = getTimestamp();
        t->last_heartbeat = getTimestamp();
        g_tunnels[client_fd] = t;
        g_stats.tunnels_opened++;
        g_loop.setInterest(client_fd, true, true);   // 握手阶段双向

        LOG_INFO_FMT_M(MOD_SERVER_MAIN, "New client tunnel: IP=%s, FD=%d", t->client_ip.c_str(), client_fd);
    }
}

void doAcceptUser(int listen_fd) {
    auto port_it = g_listen_fd_to_port.find(listen_fd);
    if (port_it == g_listen_fd_to_port.end()) return;
    int public_port = port_it->second;

    int accepted = 0;
    while (accepted < 64) {
        struct sockaddr_in client_addr;
#ifdef _WIN32
        int addr_len = sizeof(client_addr);
#else
        socklen_t addr_len = sizeof(client_addr);
#endif
        int user_fd = accept(listen_fd, (struct sockaddr*)&client_addr, &addr_len);
        if (user_fd < 0) {
            if (!wouldBlock()) {
                LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "Accept error for port %d, errno=%d", public_port, errno);
            }
            break;
        }
        setNonBlocking(user_fd);
        setSocketOptions(user_fd);
        handleUserConnection(user_fd, public_port);
        accepted++;
    }
}

// ============================ 主函数 ============================

int main(int argc, char* argv[]) {
    std::signal(SIGSEGV, crashHandler);
    std::signal(SIGABRT, crashHandler);
#ifndef _WIN32
    std::signal(SIGBUS, crashHandler);
    std::signal(SIGILL, crashHandler);
    std::signal(SIGFPE, crashHandler);
    std::signal(SIGPIPE, SIG_IGN);
#endif

#ifdef _WIN32
    WSADATA wsaData;
    int wsa_ret = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (wsa_ret != 0) {
        fprintf(stderr, "WSAStartup failed: %d\n", wsa_ret);
        return 1;
    }
#endif

    std::string config_file = "config.ini";
    if (argc > 1) config_file = argv[1];
    parseConfig(config_file);

    g_logger = new Logger("Server");
    g_logger->init(g_config.log_config);

    LOG_INFO_M(MOD_SERVER_MAIN, "ChireNat Server starting...");
    LOG_INFO_FMT_M(MOD_SERVER_MAIN,
        "Config: ctrl_port=%d, buf_size=%d, watermark=%zuMB, bandwidth_limit=%dkbps, heartbeat_timeout=%ds, auth_timeout=%ds",
        g_config.ctrl_port, g_config.buf_size, g_config.send_watermark / (1024 * 1024),
        g_config.bandwidth_limit_kbps, g_config.heartbeat_timeout, g_config.auth_timeout);

    if (g_config.use_token_auth) {
        LOG_INFO_M(MOD_SERVER_AUTH, "Token authentication enabled (async)");
        LOG_INFO_FMT_M(MOD_SERVER_AUTH, "API server: %s:%d", g_config.api_server_url.c_str(), g_config.api_server_port);
        if (g_config.api_key.empty()) {
            LOG_WARN_M(MOD_SERVER_AUTH, "API key not configured! Token auth will fail. Set API_KEY in config.ini");
        }
    } else {
        // 安全：不再打印密码明文
        LOG_INFO_M(MOD_SERVER_AUTH, "Password authentication enabled");
        LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Loading port mapping rules: %d mappings", (int)g_config.mappings.size());
    }

#ifdef _WIN32
    const char* event_loop_backend = "select (Windows fallback)";
#else
    const char* event_loop_backend = "epoll (level-triggered)";
#endif
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Event loop: %s", event_loop_backend);

    g_thread_pool = new ThreadPool((size_t)g_config.worker_threads);
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Auth thread pool created with %d workers", g_config.worker_threads);

    initSSL();
    g_ssl_ctx_global = createSSLContext();
    if (!g_ssl_ctx_global) {
        LOG_ERROR_M(MOD_SERVER_SSL, "Failed to create SSL context");
        return 1;
    }

    if (!g_loop.init()) {
        LOG_ERROR_M(MOD_SERVER_EPOLL, "Failed to initialize event loop");
        return 1;
    }

    g_ctrl_fd = createListenSocket(g_config.ctrl_port);
    if (g_ctrl_fd < 0) {
        LOG_ERROR_FMT_M(MOD_SERVER_MAIN, "Failed to listen on control port %d", g_config.ctrl_port);
        return 1;
    }
    LOG_INFO_FMT_M(MOD_SERVER_MAIN, "Control port listening on %d, FD=%d", g_config.ctrl_port, g_ctrl_fd);
    g_loop.setInterest(g_ctrl_fd, true, false);

    if (!g_config.use_token_auth) {
        for (const auto& m : g_config.mappings) {
            int fd = createListenSocket(m.public_port);
            if (fd < 0) {
                LOG_ERROR_FMT_M(MOD_SERVER_MAPPORT, "Failed to listen on public port %d", m.public_port);
                continue;
            }
            g_listen_fd_to_port[fd] = m.public_port;
            g_port_to_listen_fd[m.public_port] = fd;
            g_loop.setInterest(fd, true, false);
            LOG_INFO_FMT_M(MOD_SERVER_MAPPORT, "Listening on public port %d, FD=%d", m.public_port, fd);
        }
    } else {
        LOG_INFO_M(MOD_SERVER_MAIN, "Token auth mode: public ports allocated dynamically from API mappings");
    }

    // 优雅退出（P2）
    std::signal(SIGINT, shutdownHandler);
#ifndef _WIN32
    std::signal(SIGTERM, shutdownHandler);
#endif

    LOG_INFO_M(MOD_SERVER_MAIN, "ChireNat Server started successfully");

    uint64_t last_cleanup = getTimestampMs();
    uint64_t last_stats = getTimestampMs();

    std::vector<FdEvent> events;
    while (g_running.load()) {
        drainAuthResults();

        uint64_t now_ms = getTimestampMs();
        if (now_ms - last_cleanup >= 1000) {
            cleanupConnections();
            last_cleanup = now_ms;
        }
        if (now_ms - last_stats >= (uint64_t)g_config.stats_interval * 1000) {
            logStats();
            last_stats = now_ms;
        }

        int n = g_loop.wait(events, 1000);
        if (n < 0) {
#ifdef _WIN32
            int err = WSAGetLastError();
            if (err == WSAEINTR) continue;
#else
            if (errno == EINTR) continue;
#endif
            LOG_ERROR_FMT_M(MOD_SERVER_EPOLL, "Event wait error, errno=%d", errno);
            break;
        }

        for (const FdEvent& ev : events) {
            int fd = ev.fd;
            if (fd == g_ctrl_fd) {
                if (ev.readable) doAcceptControl();
                continue;
            }

            // 监听 socket（user 接入）
            if (g_listen_fd_to_port.count(fd)) {
                if (ev.readable) doAcceptUser(fd);
                continue;
            }

            // 隧道 socket
            if (g_tunnels.count(fd)) {
                // 每个分支独立查找，防止同批次内前序事件关闭对象后悬垂访问
                if (ev.readable) {
                    auto it = g_tunnels.find(fd);
                    if (it != g_tunnels.end()) onTunnelReadable(it->second);
                }
                if (ev.writable) {
                    auto it = g_tunnels.find(fd);
                    if (it != g_tunnels.end()) onTunnelWritable(it->second);
                }
                continue;
            }

            // 用户连接
            if (ev.readable) {
                onUserReadable(fd);
            }
            if (ev.writable) {
                auto it = g_user_fd_to_conn.find(fd);
                if (it != g_user_fd_to_conn.end()) onUserWritable(fd);
            }
        }
    }

    // 优雅关闭
    LOG_INFO_M(MOD_SERVER_MAIN, "Shutting down, closing all connections...");
    std::vector<ClientTunnel*> tunnels;
    for (auto& kv : g_tunnels) tunnels.push_back(kv.second);
    for (ClientTunnel* t : tunnels) closeTunnel(t);

    for (auto& kv : g_port_to_listen_fd) {
        g_loop.remove(kv.second);
        close_socket(kv.second);
    }
    if (g_ctrl_fd >= 0) {
        g_loop.remove(g_ctrl_fd);
        close_socket(g_ctrl_fd);
    }
    for (auto& kv : g_pending_conns) {
        close_socket(kv.fd);
    }

    SSL_CTX_free(g_ssl_ctx_global);
    delete g_thread_pool;
    g_thread_pool = nullptr;

    LOG_INFO_M(MOD_SERVER_MAIN, "Shutdown completed");
    if (g_logger) {
        g_logger->close();
        delete g_logger;
        g_logger = nullptr;
    }

#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
