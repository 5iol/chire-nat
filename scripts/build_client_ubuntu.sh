#!/bin/bash
# ChireNat 客户端编译脚本（Ubuntu24）

set -e

PROJECT_DIR="$(dirname "$0")/.."

echo "========================================"
echo "Installing dependencies..."
echo "========================================"

sudo apt update
sudo apt install -y build-essential libssl-dev

echo "========================================"
echo "Compiling ChireNat Client..."
echo "========================================"

mkdir -p "$PROJECT_DIR/bin"

g++ -std=c++17 -Wall -O2 -o "$PROJECT_DIR/bin/nat_client" "$PROJECT_DIR/src/client/nat_client.cpp" \
    -lssl -lcrypto -lpthread \
    -I"$PROJECT_DIR/openssl-install/include" \
    -I"$PROJECT_DIR/include" \
    -L"$PROJECT_DIR/openssl-install/lib"

if [ $? -eq 0 ]; then
    echo "========================================"
    echo "Compilation successful!"
    echo "========================================"
    echo "Client binary: $PROJECT_DIR/bin/nat_client"
    echo ""
    echo "Usage:"
    echo "  ./nat_client [config.ini]"
    echo ""
    echo "Default config path: ./config.ini"
else
    echo "Compilation failed!"
    exit 1
fi