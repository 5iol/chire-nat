#!/bin/bash
# ChireNat 服务端编译脚本（Ubuntu 24）

set -e

PROJECT_DIR="$(dirname "$0")/.."

echo "========================================"
echo "Installing dependencies..."
echo "========================================"

sudo apt update
sudo apt install -y build-essential libssl-dev

echo "========================================"
echo "Detecting OpenSSL version..."
echo "========================================"

# 检测 OpenSSL 版本
OPENSSL_VERSION=$(openssl version | grep -oP '\d+\.\d+' | head -1)
echo "System OpenSSL version: $OPENSSL_VERSION"

# 检查是否为 OpenSSL 3.x
IS_OPENSSL3=false
if [[ "$OPENSSL_VERSION" == "3."* ]]; then
    IS_OPENSSL3=true
    echo "OpenSSL 3.x detected, enabling compatibility mode"
fi

echo "========================================"
echo "Compiling ChireNat Server..."
echo "========================================"

mkdir -p "$PROJECT_DIR/bin"

# 编译选项
CXXFLAGS="-std=c++17 -Wall -O2"
INCLUDES="-I"$PROJECT_DIR"/include"
LDFLAGS="-lssl -lcrypto -lpthread"

# OpenSSL 3.x 兼容处理
if [ "$IS_OPENSSL3" = true ]; then
    CXXFLAGS="$CXXFLAGS -DOPENSSL_API_COMPAT=0x10100000L"
    echo "Using OpenSSL 3.x with API compatibility layer"
fi

g++ $CXXFLAGS -o "$PROJECT_DIR/bin/nat_server" "$PROJECT_DIR/src/server/nat_server.cpp" \
    $INCLUDES \
    $LDFLAGS

if [ $? -eq 0 ]; then
    echo "========================================"
    echo "Compilation successful!"
    echo "========================================"
    echo "Server binary: $PROJECT_DIR/bin/nat_server"
    echo ""
    echo "Usage:"
    echo "  ./nat_server [config.ini]"
    echo ""
    echo "Default config path: ./config.ini"
else
    echo "Compilation failed!"
    exit 1
fi