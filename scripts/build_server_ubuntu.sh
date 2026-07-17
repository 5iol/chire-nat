#!/bin/bash
# ChireNat 服务端编译脚本（Ubuntu24）

set -e

PROJECT_DIR="$(dirname "$0")/.."

echo "========================================"
echo "Installing dependencies..."
echo "========================================"

sudo apt update
sudo apt install -y build-essential libssl-dev

echo "========================================"
echo "Compiling ChireNat Server..."
echo "========================================"

mkdir -p "$PROJECT_DIR/bin"

g++ -std=c++17 -Wall -O2 -o "$PROJECT_DIR/bin/nat_server" "$PROJECT_DIR/src/server/nat_server.cpp" \
    -lssl -lcrypto -lpthread \
    -I"$PROJECT_DIR/openssl-install/include" \
    -I"$PROJECT_DIR/include" \
    -L"$PROJECT_DIR/openssl-install/lib"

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