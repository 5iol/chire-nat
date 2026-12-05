# ChireNat

A lightweight, secure NAT traversal solution built with C++17.

**简体中文** | [English](#english)

---

## 项目简介

ChireNat 是一个基于 C++17 开发的轻量级安全 NAT 穿透解决方案，支持 TCP 端口映射，通过 SSL/TLS 加密通信保证数据安全。

### 主要特性

- ✅ **跨平台支持**：Windows 和 Ubuntu Linux
- ✅ **SSL/TLS 加密**：基于 OpenSSL 实现安全通信
- ✅ **端口映射**：支持多端口同时映射
- ✅ **自动重连**：网络断开后自动重连
- ✅ **心跳检测**：保持连接活跃状态
- ✅ **系统托盘**：Windows 客户端支持最小化到系统托盘
- ✅ **多线程处理**：高效的并发连接处理

### 技术栈

- **语言**: C++17
- **加密库**: OpenSSL 1.1.1+ / 3.x
- **构建工具**: CMake / MSVC / GCC
- **平台**: Windows 10+/Ubuntu 20.04+

---

## 快速开始

### 环境要求

| 平台 | 要求 |
|------|------|
| Windows | Visual Studio 2022 或更高版本 |
| Ubuntu | build-essential, libssl-dev |

### OpenSSL 安装

#### Windows

1. 下载地址：https://slproweb.com/products/Win32OpenSSL.html
2. 选择 **Win64 OpenSSL v1.1.1w** 或 **Win64 OpenSSL v3.x**（Development Version）
3. 安装到默认路径 `C:\OpenSSL-Win64`

#### Ubuntu

```bash
sudo apt update
sudo apt install -y libssl-dev
```

### 编译

#### Windows

```bash
# 使用脚本编译客户端
scripts/build_client_vs2022.bat

# 使用脚本编译服务端
scripts/build_server_vs2022.bat
```

#### Ubuntu

```bash
# 编译客户端
bash scripts/build_client_ubuntu.sh

# 编译服务端
bash scripts/build_server_ubuntu.sh
```

> **注意**：编译脚本会自动检测系统的 OpenSSL 版本，并添加兼容性编译选项。支持 OpenSSL 1.1.x 和 OpenSSL 3.x。

#### CMake

```bash
mkdir build && cd build
cmake ..
make -j$(nproc)
```

### 运行

#### 服务端

```bash
# Windows
bin/nat_server.exe config.ini

# Ubuntu
./bin/nat_server config.ini
```

#### 客户端

```bash
# Windows
bin/nat_client.exe config.ini

# Ubuntu
./bin/nat_client config.ini
```

---

## 配置文件

### 服务端配置 (config.ini)

```ini
[server]
; 控制端口，客户端通过此端口连接
ctrl_port = 9000
; 连接密码，客户端必须匹配此密码
password = chirenat_pass
; 工作线程数
worker_threads = 4
; 缓冲区大小（字节）
buf_size = 65536
; 最大并发连接数
max_connections = 1024
; 是否启用日志（1=启用，0=禁用）
log_enable = 1
; 日志级别（0=DEBUG, 1=INFO, 2=WARN, 3=ERROR）
log_level = 2
; 日志输出目录
log_path = ./log/
```

### 客户端配置 (config.ini)

```ini
[client]
; 服务端公网 IP 地址
server_ip = your_server_ip
; 服务端控制端口
server_ctrl_port = 9000
; 连接密码，必须与服务端一致
password = chirenat_pass
; 工作线程数
worker_threads = 4
; 缓冲区大小（字节）
buf_size = 65536
; 重连间隔（秒）
reconnect_interval = 3
; 心跳间隔（秒）
heartbeat_interval = 3
; 是否启用日志（1=启用，0=禁用）
log_enable = 1
; 日志级别（0=DEBUG, 1=INFO, 2=WARN, 3=ERROR）
log_level = 2
; 日志输出目录
log_path = ./log/

[mappings]
; 端口映射规则：服务端端口,本地IP,本地端口
; 示例：将服务端的 8080 端口映射到本地 127.0.0.1:80
mapping_1 = 8080,127.0.0.1,80
; 示例：将服务端的 3389 端口映射到本地 127.0.0.1:3389（远程桌面）
mapping_2 = 3389,127.0.0.1,3389
; 示例：将服务端的 8081 端口映射到局域网内其他设备
mapping_3 = 8081,192.168.1.100,8080
```

---

## 项目结构

```
ChireNat/
├── bin/                  # 编译输出目录
│   ├── nat_client.exe    # 客户端可执行文件
│   └── nat_server.exe    # 服务端可执行文件
├── src/                  # 源代码目录
│   ├── client/           # 客户端代码
│   │   └── nat_client.cpp
│   ├── server/           # 服务端代码
│   │   └── nat_server.cpp
│   └── common/           # 公共代码（预留）
├── include/              # 头文件目录
│   └── chirenat/         # 项目头文件
│       ├── logger.h      # 日志模块
│       ├── tray_icon.h   # 系统托盘模块
│       └── thread_pool.h # 线程池模块
├── scripts/              # 编译脚本
│   ├── build_client_vs2022.bat   # Windows客户端编译
│   ├── build_server_vs2022.bat   # Windows服务端编译
│   ├── build_client_ubuntu.sh    # Ubuntu客户端编译
│   ├── build_server_ubuntu.sh    # Ubuntu服务端编译
│   ├── generate_cert.bat         # 证书生成脚本
│   ├── package.bat               # 打包脚本
│   └── chirenat.service          # Linux服务配置
├── tests/                # 测试目录（预留）
├── assets/               # 资源文件
│   └── logo.png          # 系统托盘图标
├── certs/                # SSL 证书
│   ├── server.crt        # 服务端证书
│   └── server.key        # 服务端私钥
├── lib/                  # 第三方依赖库（预留）
├── CMakeLists.txt        # CMake 配置
├── LICENSE               # 开源许可证
└── README.md             # 项目说明
```

---

## 使用说明

### 部署流程

1. **准备公网服务器**：需要一台具有公网 IP 的服务器（如阿里云、腾讯云等）
2. **安装依赖**：在服务器上安装 OpenSSL 开发库
3. **编译服务端**：在服务器上编译 nat_server
4. **生成证书**：使用 `scripts/generate_cert.bat` 生成 SSL 证书
5. **配置服务端**：修改 `config.ini`，设置密码和端口
6. **启动服务端**：运行 `nat_server.exe` 或 `./nat_server`
7. **配置客户端**：修改客户端的 `config.ini`，设置服务器 IP 和端口映射
8. **启动客户端**：运行 `nat_client.exe` 或 `./nat_client`
9. **访问服务**：通过服务器的公网 IP 和映射端口访问内网服务

### 端口映射示例

假设服务端公网 IP 为 `123.45.67.89`，配置如下：

```ini
[mappings]
mapping_1 = 8080,127.0.0.1,80
mapping_2 = 3389,127.0.0.1,3389
```

则可以通过以下方式访问内网服务：

| 访问地址 | 实际访问 | 说明 |
|----------|----------|------|
| `http://123.45.67.89:8080` | 内网 `127.0.0.1:80` | 访问内网 Web 服务 |
| `123.45.67.89:3389` | 内网 `127.0.0.1:3389` | 远程桌面连接 |

### 系统托盘功能（Windows）

Windows 客户端支持系统托盘功能：

- **双击托盘图标**：显示或隐藏客户端窗口
- **右键菜单**：
  - **Open Nat**：显示/隐藏客户端窗口
  - **Exit**：退出客户端

### 证书生成

使用脚本生成自签名证书：

```bash
# Windows
scripts/generate_cert.bat

# Ubuntu
bash scripts/generate_cert.sh
```

生成的证书会存放在 `certs/` 目录下。

### Linux 服务部署

将 ChireNat 部署为 Linux 系统服务：

1. 修改 `scripts/chirenat.service` 中的路径配置
2. 复制到系统服务目录：
   ```bash
   sudo cp scripts/chirenat.service /etc/systemd/system/
   ```
3. 启用并启动服务：
   ```bash
   sudo systemctl daemon-reload
   sudo systemctl enable chirenat
   sudo systemctl start chirenat
   ```

---

## 常见问题

### Q: 编译时提示找不到 OpenSSL？

**A:** 确保已安装 OpenSSL 开发版本，并配置正确的路径。

### Q: 客户端无法连接服务端？

**A:** 检查以下几点：
1. 服务端是否正常运行
2. 服务器防火墙是否开放控制端口（默认为 9000）
3. 客户端配置中的服务器 IP 和端口是否正确
4. 密码是否与服务端一致

### Q: 端口映射不生效？

**A:** 检查以下几点：
1. 服务器防火墙是否开放映射的端口
2. 本地服务是否正常运行
3. 映射规则格式是否正确（服务端端口,本地IP,本地端口）

### Q: Windows 客户端最小化后找不到窗口？

**A:** 客户端已最小化到系统托盘，双击托盘图标即可显示窗口。

---

## 许可证

### ChireNat 项目许可证

MIT License - 详见 [LICENSE](LICENSE)

### 第三方依赖许可证

| 依赖 | 许可证 | 说明 |
|------|--------|------|
| OpenSSL | OpenSSL License | 加密库，用于 SSL/TLS 通信 |

#### OpenSSL License

OpenSSL is licensed under the OpenSSL License and the SSLeay License, which are compatible with the MIT License.

```
Copyright (c) 1998-2024 The OpenSSL Project.  All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

1. Redistributions of source code must retain the copyright
   notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the copyright
   notice, this list of conditions and the following disclaimer in
   the documentation and/or other materials provided with the
   distribution.

3. All advertising materials mentioning features or use of this
   software must display the following acknowledgment:
   "This product includes software developed by the OpenSSL Project
   for use in the OpenSSL Toolkit. (http://www.openssl.org/)"

4. The names "OpenSSL Toolkit" and "OpenSSL Project" must not be used to
   endorse or promote products derived from this software without
   prior written permission. For written permission, please contact
   openssl-core@openssl.org.

5. Products derived from this software may not be called "OpenSSL"
   nor may "OpenSSL" appear in their names without prior written
   permission of the OpenSSL Project.

6. Redistributions of any form whatsoever must retain the following
   acknowledgment:
   "This product includes software developed by the OpenSSL Project
   for use in the OpenSSL Toolkit (http://www.openssl.org/)"

THIS SOFTWARE IS PROVIDED BY THE OpenSSL PROJECT ``AS IS'' AND ANY
EXPRESSED OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE OpenSSL PROJECT OR
ITS CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED
OF THE POSSIBILITY OF SUCH DAMAGE.

This license incorporates the terms and conditions of the SSLeay license:

Copyright (C) 1995-1998 Eric Young (eay@cryptsoft.com)
All rights reserved.

This package is an SSL implementation written
by Eric Young (eay@cryptsoft.com).
The implementation was written so as to conform with Netscapes SSL.

This library is free for commercial and non-commercial use as long as
the following conditions are aheared to.  The following conditions
apply to all code found in this distribution, be it the RC4, RSA,
lhash, DES, etc., code; not just the SSL code.  The SSL documentation
included with this distribution is covered by the same copyright terms
except that the holder is Tim Hudson (tjh@cryptsoft.com).

Copyright remains Eric Young's, and as such any Copyright notices in
the code are not to be removed.
If this package is used in a product, Eric Young should be given attribution
as the author of the parts of the library used.
This can be in the form of a textual message at program startup or
in documentation (online or textual) provided with the package.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

1. Redistributions of source code must retain the copyright
   notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

3. All advertising materials mentioning features or use of this software
   must display the following acknowledgement:
   "This product includes cryptographic software written by
    Eric Young (eay@cryptsoft.com)"
   The word 'cryptographic' can be left out if the rouines from the library
   being used are not cryptographic related :-).

4. If you include any Windows specific code (or a derivative thereof) from
   the apps directory (application code) you must include an acknowledgement:
   "This product includes software written by Tim Hudson (tjh@cryptsoft.com)"

THIS SOFTWARE IS PROVIDED BY ERIC YOUNG ``AS IS'' AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
SUCH DAMAGE.

The licence and distribution terms for any publically available version or
derivative of this code cannot be changed.  i.e. this code cannot simply be
copied and put under another distribution licence
[including the GNU Public Licence.]
```

---

## English

## Project Introduction

ChireNat is a lightweight, secure NAT traversal solution built with C++17. It supports TCP port mapping and ensures data security through SSL/TLS encrypted communication.

### Main Features

- ✅ **Cross-platform**: Windows and Ubuntu Linux
- ✅ **SSL/TLS Encryption**: Secure communication based on OpenSSL
- ✅ **Port Mapping**: Support for multiple concurrent port mappings
- ✅ **Auto Reconnect**: Automatic reconnection after network disconnection
- ✅ **Heartbeat Detection**: Keep connections active
- ✅ **System Tray**: Windows client supports minimizing to system tray
- ✅ **Multi-threading**: Efficient concurrent connection handling

### Technology Stack

- **Language**: C++17
- **Crypto Library**: OpenSSL 1.1.1+ / 3.x
- **Build Tools**: CMake / MSVC / GCC
- **Platform**: Windows 10+/Ubuntu 20.04+

---

## Quick Start

### Requirements

| Platform | Requirements |
|----------|-------------|
| Windows | Visual Studio 2022 or later |
| Ubuntu | build-essential, libssl-dev |

### OpenSSL Installation

#### Windows

1. Download: https://slproweb.com/products/Win32OpenSSL.html
2. Select **Win64 OpenSSL v1.1.1w** or **Win64 OpenSSL v3.x** (Development Version)
3. Install to default path `C:\OpenSSL-Win64`

#### Ubuntu

```bash
sudo apt update
sudo apt install -y libssl-dev
```

### Compilation

#### Windows

```bash
# Build client
scripts/build_client_vs2022.bat

# Build server
scripts/build_server_vs2022.bat
```

#### Ubuntu

```bash
# Build client
bash scripts/build_client_ubuntu.sh

# Build server
bash scripts/build_server_ubuntu.sh
```

#### CMake

```bash
mkdir build && cd build
cmake ..
make -j$(nproc)
```

### Running

#### Server

```bash
# Windows
bin/nat_server.exe config.ini

# Ubuntu
./bin/nat_server config.ini
```

#### Client

```bash
# Windows
bin/nat_client.exe config.ini

# Ubuntu
./bin/nat_client config.ini
```

---

## Configuration

### Server Config (config.ini)

```ini
[server]
; Control port for client connections
ctrl_port = 9000
; Connection password (must match client)
password = chirenat_pass
; Number of worker threads
worker_threads = 4
; Buffer size in bytes
buf_size = 65536
; Maximum concurrent connections
max_connections = 1024
; Enable logging (1=enabled, 0=disabled)
log_enable = 1
; Log level (0=DEBUG, 1=INFO, 2=WARN, 3=ERROR)
log_level = 2
; Log output directory
log_path = ./log/
```

### Client Config (config.ini)

```ini
[client]
; Server public IP address
server_ip = your_server_ip
; Server control port
server_ctrl_port = 9000
; Connection password (must match server)
password = chirenat_pass
; Number of worker threads
worker_threads = 4
; Buffer size in bytes
buf_size = 65536
; Reconnection interval in seconds
reconnect_interval = 3
; Heartbeat interval in seconds
heartbeat_interval = 3
; Enable logging (1=enabled, 0=disabled)
log_enable = 1
; Log level (0=DEBUG, 1=INFO, 2=WARN, 3=ERROR)
log_level = 2
; Log output directory
log_path = ./log/

[mappings]
; Port mapping rules: server_port,local_ip,local_port
mapping_1 = 8080,127.0.0.1,80
mapping_2 = 3389,127.0.0.1,3389
mapping_3 = 8081,192.168.1.100,8080
```

---

## Project Structure

```
ChireNat/
├── bin/                  # Build output directory
│   ├── nat_client.exe    # Client executable
│   └── nat_server.exe    # Server executable
├── src/                  # Source code directory
│   ├── client/           # Client code
│   │   └── nat_client.cpp
│   ├── server/           # Server code
│   │   └── nat_server.cpp
│   └── common/           # Common code (reserved)
├── include/              # Header files directory
│   └── chirenat/         # Project headers
│       ├── logger.h      # Logging module
│       ├── tray_icon.h   # System tray module
│       └── thread_pool.h # Thread pool module
├── scripts/              # Build scripts
│   ├── build_client_vs2022.bat
│   ├── build_server_vs2022.bat
│   ├── build_client_ubuntu.sh
│   ├── build_server_ubuntu.sh
│   ├── generate_cert.bat
│   ├── package.bat
│   └── chirenat.service
├── tests/                # Test directory (reserved)
├── assets/               # Resource files
│   └── logo.png          # System tray icon
├── certs/                # SSL certificates
│   ├── server.crt        # Server certificate
│   └── server.key        # Server private key
├── lib/                  # Third-party libraries (reserved)
├── CMakeLists.txt        # CMake configuration
├── LICENSE               # License file
└── README.md             # Project documentation
```

---

## Usage

### Deployment Steps

1. **Prepare Public Server**: Get a server with public IP (e.g., Alibaba Cloud, Tencent Cloud)
2. **Install Dependencies**: Install OpenSSL development libraries on the server
3. **Build Server**: Compile nat_server on the server
4. **Generate Certificates**: Use `scripts/generate_cert.bat` to generate SSL certificates
5. **Configure Server**: Modify `config.ini`, set password and port
6. **Start Server**: Run `nat_server.exe` or `./nat_server`
7. **Configure Client**: Modify client's `config.ini`, set server IP and port mappings
8. **Start Client**: Run `nat_client.exe` or `./nat_client`
9. **Access Services**: Access internal services via server's public IP and mapped ports

### Port Mapping Example

Assuming server public IP is `123.45.67.89`:

```ini
[mappings]
mapping_1 = 8080,127.0.0.1,80
mapping_2 = 3389,127.0.0.1,3389
```

Access internal services:

| Access Address | Target | Description |
|----------------|--------|-------------|
| `http://123.45.67.89:8080` | `127.0.0.1:80` | Access internal web service |
| `123.45.67.89:3389` | `127.0.0.1:3389` | Remote desktop connection |

### System Tray (Windows)

Windows client supports system tray:

- **Double-click tray icon**: Show or hide the client window
- **Right-click menu**:
  - **Open Nat**: Show/hide client window
  - **Exit**: Exit the client

### Certificate Generation

Generate self-signed certificates:

```bash
# Windows
scripts/generate_cert.bat

# Ubuntu
bash scripts/generate_cert.sh
```

Certificates will be saved in `certs/` directory.

### Linux Service Deployment

Deploy ChireNat as a system service:

1. Modify paths in `scripts/chirenat.service`
2. Copy to system service directory:
   ```bash
   sudo cp scripts/chirenat.service /etc/systemd/system/
   ```
3. Enable and start the service:
   ```bash
   sudo systemctl daemon-reload
   sudo systemctl enable chirenat
   sudo systemctl start chirenat
   ```

---

## FAQ

### Q: Compilation fails with "OpenSSL not found"?

**A:** Ensure OpenSSL development version is installed with correct paths.

### Q: Client cannot connect to server?

**A:** Check:
1. Server is running properly
2. Firewall allows control port (default 9000)
3. Server IP and port in client config are correct
4. Password matches server

### Q: Port mapping not working?

**A:** Check:
1. Server firewall allows mapped ports
2. Local service is running
3. Mapping format is correct: `server_port,local_ip,local_port`

### Q: Windows client window disappears after minimize?

**A:** Client is minimized to system tray. Double-click the tray icon to show.

---

## License

### ChireNat Project License

MIT License - See [LICENSE](LICENSE) for details

### Third-Party Dependency Licenses

| Dependency | License | Description |
|------------|---------|-------------|
| OpenSSL | OpenSSL License | Cryptographic library used for SSL/TLS communication |

#### OpenSSL License

OpenSSL is licensed under the OpenSSL License and the SSLeay License, which are compatible with the MIT License.

```
Copyright (c) 1998-2024 The OpenSSL Project.  All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

1. Redistributions of source code must retain the copyright
   notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the copyright
   notice, this list of conditions and the following disclaimer in
   the documentation and/or other materials provided with the
   distribution.

3. All advertising materials mentioning features or use of this
   software must display the following acknowledgment:
   "This product includes software developed by the OpenSSL Project
   for use in the OpenSSL Toolkit. (http://www.openssl.org/)"

4. The names "OpenSSL Toolkit" and "OpenSSL Project" must not be used to
   endorse or promote products derived from this software without
   prior written permission. For written permission, please contact
   openssl-core@openssl.org.

5. Products derived from this software may not be called "OpenSSL"
   nor may "OpenSSL" appear in their names without prior written
   permission of the OpenSSL Project.

6. Redistributions of any form whatsoever must retain the following
   acknowledgment:
   "This product includes software developed by the OpenSSL Project
   for use in the OpenSSL Toolkit (http://www.openssl.org/)"

THIS SOFTWARE IS PROVIDED BY THE OpenSSL PROJECT ``AS IS'' AND ANY
EXPRESSED OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE OpenSSL PROJECT OR
ITS CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED
OF THE POSSIBILITY OF SUCH DAMAGE.

This license incorporates the terms and conditions of the SSLeay license:

Copyright (C) 1995-1998 Eric Young (eay@cryptsoft.com)
All rights reserved.

This package is an SSL implementation written
by Eric Young (eay@cryptsoft.com).
The implementation was written so as to conform with Netscapes SSL.

This library is free for commercial and non-commercial use as long as
the following conditions are aheared to.  The following conditions
apply to all code found in this distribution, be it the RC4, RSA,
lhash, DES, etc., code; not just the SSL code.  The SSL documentation
included with this distribution is covered by the same copyright terms
except that the holder is Tim Hudson (tjh@cryptsoft.com).

Copyright remains Eric Young's, and as such any Copyright notices in
the code are not to be removed.
If this package is used in a product, Eric Young should be given attribution
as the author of the parts of the library used.
This can be in the form of a textual message at program startup or
in documentation (online or textual) provided with the package.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

1. Redistributions of source code must retain the copyright
   notice, this list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

3. All advertising materials mentioning features or use of this software
   must display the following acknowledgement:
   "This product includes cryptographic software written by
    Eric Young (eay@cryptsoft.com)"
   The word 'cryptographic' can be left out if the rouines from the library
   being used are not cryptographic related :-).

4. If you include any Windows specific code (or a derivative thereof) from
   the apps directory (application code) you must include an acknowledgement:
   "This product includes software written by Tim Hudson (tjh@cryptsoft.com)"

THIS SOFTWARE IS PROVIDED BY ERIC YOUNG ``AS IS'' AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
SUCH DAMAGE.

The licence and distribution terms for any publically available version or
derivative of this code cannot be changed.  i.e. this code cannot simply be
copied and put under another distribution licence
[including the GNU Public Licence.]
```