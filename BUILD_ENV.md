# ChireNat 高性能加密NAT内网穿透系统 - 编译环境使用说明

## 一、项目概述

ChireNat 是一个基于 C++17 开发的**高性能、加密、高并发、多端口映射**的 NAT 内网穿透系统，分为 Linux 服务端（公网部署）和 Windows 客户端（内网部署）。

### 核心能力

| 特性 | 说明 |
|------|------|
| **高并发架构** | 服务端采用 Linux epoll 多路复用，支持海量并发连接 |
| **全程SSL加密** | 基于 OpenSSL TLS1.2/1.3，控制通道和业务流量全程加密 |
| **多协议支持** | HTTP、HTTPS、SSH、Git、MySQL、Redis、PostgreSQL 等 |
| **多端口映射** | 支持公网多端口一对一映射内网不同服务端口 |
| **智能心跳保活** | 3秒心跳间隔，10秒超时判定，自动断线重连 |
| **安全鉴权机制** | 客户端密码校验，拒绝非法设备接入 |
| **跨平台适配** | 服务端 Ubuntu24，客户端 Windows VS2022 |

## 二、支持的协议与端口

| 协议 | 公网端口 | 内网端口 | 超时 | 用途 |
|------|----------|----------|------|------|
| HTTP | 80 | 8080 | 60s | Web服务 |
| HTTPS | 443 | 8443 | 60s | 加密Web服务 |
| MySQL | 3306 | 3306 | 300s | 数据库 |
| SSH | 2222 | 22 | 300s | 远程管理 |
| Git | 9418 | 9418 | 300s | Git版本控制 |
| Redis | 6379 | 6379 | 300s | 缓存服务 |
| PostgreSQL | 5432 | 5432 | 300s | 数据库 |
| 通用HTTP | 8080 | 8080 | 60s | 自定义Web服务 |

## 三、系统架构

```
外网用户 → 公网服务器（epoll服务端） → SSL加密隧道 → Windows内网客户端 → 内网本地服务
     ↓                                   ↓
  多端口监听(80/443/3306/2222/9418)   多端口转发(8080/8443/3306/22/9418)
```

## 四、编译工具链

### 4.1 服务端（Ubuntu24）

| 属性 | 值 |
|------|-----|
| 编译器 | g++ 11.4+ (C++17) |
| 依赖 | libssl-dev (OpenSSL 3.0+) |
| 构建工具 | bash shell |

### 4.2 客户端（Windows）

| 属性 | 值 |
|------|-----|
| 编译器 | MSVC 2022 (x64) |
| 依赖 | OpenSSL 1.1.1 (预编译库) |
| 构建工具 | VS2022 Developer Command Prompt |

## 五、项目目录结构

```
ChireNat/
├── client/
│   ├── nat_client.cpp       # Windows客户端源码（Winsock2+SSL）
│   └── config.ini           # 客户端配置文件
├── server/
│   ├── nat_server.cpp       # Linux服务端源码（epoll+SSL）
│   └── config.ini           # 服务端配置文件
├── certs/                   # SSL证书目录
│   ├── server.crt           # 服务端证书
│   └── server.key           # 服务端私钥
├── openssl-1.1.1-full/      # OpenSSL源码
├── openssl-install/         # OpenSSL安装目录
├── dist/                    # 打包输出目录
├── build_server_ubuntu.sh   # Ubuntu编译脚本
├── build_client_vs2022.bat  # VS2022编译脚本
├── chirenat.service         # systemd服务配置
└── BUILD_ENV.md             # 本文档
```

## 六、二进制协议格式

| 字段 | 大小 | 说明 |
|------|------|------|
| type | 2 bytes | 消息类型（大端序） |
| length | 4 bytes | payload长度（大端序） |
| payload | N bytes | 消息内容 |

**消息类型定义：**

| 类型 | 值 | 说明 |
|------|-----|------|
| MSG_AUTH | 0x01 | 客户端鉴权请求 |
| MSG_AUTH_ACK | 0x02 | 服务端鉴权响应 |
| MSG_HEARTBEAT | 0x03 | 客户端心跳 |
| MSG_HEARTBEAT_ACK | 0x04 | 服务端心跳响应 |
| MSG_CONNECT | 0x05 | 连接建立请求 |
| MSG_CONNECT_ACK | 0x06 | 连接建立响应 |
| MSG_DATA | 0x07 | 业务数据（含端口号） |
| MSG_CLOSE | 0x08 | 连接关闭通知 |

## 七、服务端编译（Ubuntu24）

### 7.1 安装依赖

```bash
sudo apt update
sudo apt install -y build-essential libssl-dev
```

### 7.2 编译命令

```bash
cd /opt/chirenat/server
g++ -std=c++17 -Wall -O2 -o nat_server nat_server.cpp \
    -lssl -lcrypto -lpthread
```

或使用编译脚本：

```bash
chmod +x build_server_ubuntu.sh
./build_server_ubuntu.sh
```

### 7.3 运行方式

```bash
# 前台运行（调试）
cd /opt/chirenat
./nat_server config.ini

# 后台运行
nohup ./nat_server config.ini > /var/log/chirenat.log 2>&1 &

# 查看日志
tail -f /var/log/chirenat.log
```

### 7.4 systemd 部署

```bash
# 复制服务文件
sudo cp chirenat.service /etc/systemd/system/

# 创建工作目录
sudo mkdir -p /opt/chirenat
sudo cp server/nat_server /opt/chirenat/
sudo cp server/config.ini /opt/chirenat/
sudo cp -r certs /opt/chirenat/

# 启动服务
sudo systemctl daemon-reload
sudo systemctl enable chirenat
sudo systemctl start chirenat

# 查看状态
sudo systemctl status chirenat
```

### 7.5 端口放行

```bash
# 放行所有需要的端口
sudo ufw allow 9000/tcp    # 控制端口
sudo ufw allow 80/tcp      # HTTP
sudo ufw allow 443/tcp     # HTTPS
sudo ufw allow 3306/tcp    # MySQL
sudo ufw allow 2222/tcp    # SSH
sudo ufw allow 8080/tcp    # 通用Web
sudo ufw allow 9418/tcp    # Git
sudo ufw allow 6379/tcp    # Redis
sudo ufw allow 5432/tcp    # PostgreSQL
sudo ufw reload
```

## 八、客户端编译（Windows VS2022）

### 8.1 环境准备

1. 安装 Visual Studio 2022（带 C++ 开发工具）
2. 安装 OpenSSL 开发库：
   - 方法一：使用 vcpkg（推荐）
     ```powershell
     vcpkg install openssl:x64-windows
     ```
   - 方法二：下载预编译版本 [Win64 OpenSSL](https://slproweb.com/products/Win32OpenSSL.html)

### 8.2 使用编译脚本

```batch
build_client_vs2022.bat
```

### 8.3 手动编译

打开 **x64 Native Tools Command Prompt for VS 2022**：

```batch
cd G:\WorkSpace\ChireNat\client

cl /EHsc /std:c++17 /W3 /O2 ^
    /I"G:\WorkSpace\ChireNat\openssl-install\include" ^
    /link /LIBPATH:"G:\WorkSpace\ChireNat\openssl-install\lib" ^
    libssl.lib libcrypto.lib ws2_32.lib crypt32.lib gdi32.lib ^
    /OUT:nat_client.exe nat_client.cpp
```

### 8.4 运行方式

```batch
cd G:\WorkSpace\ChireNat\client
nat_client.exe config.ini
```

## 九、配置文件说明

### 9.1 服务端 config.ini

```ini
# 控制端口
CTRL_PORT = 9000

# 连接密码
PASSWORD = chirenat_pass

# 心跳参数
HEARTBEAT_INTERVAL = 3
HEARTBEAT_TIMEOUT = 10

# SSL证书
CERT_FILE = certs/server.crt
KEY_FILE = certs/server.key

# 端口映射（公网端口:内网端口:超时秒）
MAPPING = 80:8080:60          # HTTP
MAPPING = 443:8443:60         # HTTPS
MAPPING = 3306:3306:300       # MySQL
MAPPING = 2222:22:300         # SSH
MAPPING = 9418:9418:300       # Git
MAPPING = 6379:6379:300       # Redis
MAPPING = 5432:5432:300       # PostgreSQL
```

### 9.2 客户端 config.ini

```ini
# 服务端IP地址
SERVER_IP = 127.0.0.1

# 服务端控制端口
SERVER_CTRL_PORT = 9000

# 连接密码（必须与服务端一致）
PASSWORD = chirenat_pass

# 心跳间隔（秒）
HEARTBEAT_INTERVAL = 3

# 重连间隔（秒）
RECONNECT_INTERVAL = 3

# 是否验证服务端SSL证书
VERIFY_CERT = false

# 端口映射（必须与服务端一致）
MAPPING = 80:8080:60
MAPPING = 443:8443:60
MAPPING = 3306:3306:300
MAPPING = 2222:22:300
MAPPING = 9418:9418:300
MAPPING = 6379:6379:300
MAPPING = 5432:5432:300
```

## 十、测试验证

### 10.1 HTTP 测试

```bash
# 在客户端启动测试HTTP服务
python -m http.server 8080

# 从外网访问
curl http://<公网IP>/
```

### 10.2 HTTPS 测试

```bash
# 在客户端启动HTTPS服务
python -m http.server 8443 --bind 0.0.0.0 --directory .

# 从外网访问（注意：需要配置SSL证书）
curl -k https://<公网IP>/
```

### 10.3 SSH 测试

```bash
# 从外网SSH到内网机器
ssh user@<公网IP> -p 2222
```

### 10.4 Git 测试

```bash
# 克隆内网Git仓库
git clone git://<公网IP>/path/to/repo.git

# 或使用HTTP协议
git clone http://<公网IP>/path/to/repo.git
```

### 10.5 MySQL 测试

```bash
# 连接内网MySQL
mysql -h <公网IP> -P 3306 -u username -p
```

## 十一、关键修复说明

### 11.1 服务端修复

| 问题 | 修复方案 |
|------|----------|
| 端口判断错误 | 使用 `g_listen_fd_to_port` 映射表替代重复创建socket |
| SSL写数据丢失 | 添加 `send_buffer` 缓冲区，处理 `SSL_ERROR_WANT_WRITE` |
| 用户连接写阻塞 | 添加 `handleUserWrite` 处理EPOLLOUT事件 |
| 连接超时 | 添加 `connectionMonitor` 线程，支持per-mapping超时配置 |

### 11.2 客户端修复

| 问题 | 修复方案 |
|------|----------|
| SSL握手失败 | 实现 `doSSLConnect()` 非阻塞重试逻辑 |
| SSL写数据丢失 | 添加 `g_send_buffer` 缓冲区 |
| 本地连接写阻塞 | 添加 `send_buffer` 和 write_fds 处理 |
| 重连失败 | 添加自动重连机制和状态清理 |

## 十二、常见问题排查

### 12.1 服务端编译错误：undefined reference to `epoll_create1'

**原因**：在非 Linux 系统编译

**解决方案**：确保在 Ubuntu/Debian 系统上编译

### 12.2 客户端编译错误：cannot find openssl headers

**原因**：OpenSSL 路径未正确配置

**解决方案**：确保 `/I` 参数指向正确的 OpenSSL include 目录

### 12.3 SSL 握手失败

**原因**：证书不匹配或路径错误

**解决方案**：
- 检查 CERT_FILE 和 KEY_FILE 路径是否正确
- 使用自签名证书时设置 VERIFY_CERT = false
- 确保证书和私钥匹配

### 12.4 客户端认证失败

**原因**：密码不匹配

**解决方案**：确保客户端和服务端的 PASSWORD 配置一致

### 12.5 端口无法访问

**原因**：防火墙/安全组未放行

**解决方案**：
- 检查服务器防火墙（ufw/firewalld）
- 检查云服务器安全组规则
- 确保服务端监听在正确端口

### 12.6 连接超时

**原因**：网络不通或端口未监听

**解决方案**：
- 使用 `telnet <IP> <PORT>` 测试端口连通性
- 检查服务端是否正常运行
- 检查路由和 NAT 设置

### 12.7 SSH/Git 连接断开

**原因**：超时时间过短

**解决方案**：将 SSH/Git 映射的超时时间设置为 300s 或更长

## 十三、性能优化建议

1. **增大文件描述符限制**：
   ```bash
   ulimit -n 65535
   echo "root soft nofile 65535" >> /etc/security/limits.conf
   ```

2. **调整内核参数**：
   ```bash
   echo "net.core.somaxconn = 65535" >> /etc/sysctl.conf
   echo "net.ipv4.tcp_max_syn_backlog = 65535" >> /etc/sysctl.conf
   sysctl -p
   ```

3. **使用非阻塞 I/O**：代码已默认实现

4. **启用 SSL 会话复用**：减少握手开销

## 十四、安全建议

1. **修改默认密码**：将 `PASSWORD` 改为强密码
2. **使用正式证书**：生产环境使用 CA 签发的证书
3. **限制端口访问**：只放行必要的端口
4. **定期更新依赖**：及时更新 OpenSSL 版本
5. **启用证书验证**：生产环境设置 `VERIFY_CERT = true`

## 十五、参考链接

- [OpenSSL 官方文档](https://www.openssl.org/docs/)
- [Linux epoll 编程指南](https://man7.org/linux/man-pages/man7/epoll.7.html)
- [Win32 OpenSSL 下载](https://slproweb.com/products/Win32OpenSSL.html)
- [vcpkg 包管理器](https://vcpkg.io/)
