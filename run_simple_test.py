# -*- coding: utf-8 -*-
"""
简化版本地集成测试
直接启动服务端、客户端，然后测试端口转发
"""
import subprocess
import time
import os
import sys
import urllib.request
import json
import signal

PROJECT_DIR = r"G:\WorkSpace\ChireNat"
LOG_DIR = os.path.join(PROJECT_DIR, "test_logs")
os.makedirs(LOG_DIR, exist_ok=True)

BIN_DIR = os.path.join(PROJECT_DIR, "bin")
SERVER_BIN = os.path.join(BIN_DIR, "nat_server.exe")
CLIENT_BIN = os.path.join(BIN_DIR, "nat_client.exe")
CLIENT_DIR = os.path.join(PROJECT_DIR, "client")

def log(msg, level="INFO"):
    timestamp = time.strftime("%H:%M:%S")
    print(f"[{timestamp}][{level}] {msg}", flush=True)

def main():
    log("=" * 50)
    log("ChireNat 简化本地测试")
    log("=" * 50)
    
    processes = []
    server_log = None
    client_log = None
    
    try:
        # Step 1: 启动 HTTP 测试服务器
        log("启动 HTTP 测试服务器 (端口 3000)...")
        http_proc = subprocess.Popen(
            ["python", os.path.join(PROJECT_DIR, "test_http_server.py")],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL
        )
        processes.append(("http_server", http_proc))
        time.sleep(2)
        
        # 验证 HTTP 服务器
        try:
            resp = urllib.request.urlopen("http://127.0.0.1:3000/test", timeout=3)
            log(f"✓ HTTP 服务器正常: {resp.read().decode()[:100]}")
        except Exception as e:
            log(f"✗ HTTP 服务器测试失败: {e}", "ERROR")
            return
        
        # Step 2: 启动 nat_server
        log("启动 nat_server (端口 9000)...")
        server_log = open(os.path.join(LOG_DIR, "server.log"), "w")
        server_proc = subprocess.Popen(
            [SERVER_BIN, os.path.join(BIN_DIR, "config.ini")],
            cwd=BIN_DIR,
            stdout=server_log,
            stderr=subprocess.STDOUT,
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP
        )
        processes.append(("nat_server", server_proc))
        time.sleep(3)
        
        if server_proc.poll() is not None:
            log("✗ nat_server 启动失败!", "ERROR")
            server_log.close()
            return
        
        log("✓ nat_server 启动成功")
        
        # Step 3: 启动 nat_client
        log("启动 nat_client (连接 127.0.0.1:9000)...")
        client_log = open(os.path.join(LOG_DIR, "client.log"), "w")
        client_proc = subprocess.Popen(
            [CLIENT_BIN, os.path.join(CLIENT_DIR, "config.ini")],
            cwd=CLIENT_DIR,
            stdout=client_log,
            stderr=subprocess.STDOUT,
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP
        )
        processes.append(("nat_client", client_proc))
        time.sleep(8)
        
        if client_proc.poll() is not None:
            log("✗ nat_client 启动失败!", "ERROR")
            client_log.close()
            return
        
        log("✓ nat_client 启动成功")
        
        # Step 4: 测试端口转发
        log("")
        log("测试端口转发 (http://127.0.0.1:8888/test)...")
        
        for i in range(3):
            try:
                start = time.time()
                resp = urllib.request.urlopen("http://127.0.0.1:8888/test", timeout=15)
                elapsed = time.time() - start
                data = resp.read().decode()
                log(f"✓ 测试 {i+1}: 状态={resp.status}, 耗时={elapsed:.3f}s")
                log(f"  响应: {data[:150]}")
                break
            except Exception as e:
                log(f"✗ 测试 {i+1}: {e}")
                time.sleep(2)
        
        # Step 5: 检查日志
        log("")
        log("检查日志...")
        
        # 关闭日志文件以刷新缓冲
        server_log.close()
        client_log.close()
        
        # 读取服务端日志
        log_files = [
            os.path.join(BIN_DIR, "log"),
            os.path.join(CLIENT_DIR, "log"),
        ]
        
        for log_dir in log_files:
            if os.path.exists(log_dir):
                files = sorted([f for f in os.listdir(log_dir) if f.endswith(".log")], reverse=True)
                for f in files[:2]:
                    log_path = os.path.join(log_dir, f)
                    try:
                        with open(log_path, "r", encoding="utf-8", errors="ignore") as fh:
                            content = fh.read()
                            log(f"日志文件: {log_path}")
                            
                            # 统计关键事件
                            keywords = [
                                ("Data forwarded to tunnel", "数据转发"),
                                ("Client authenticated", "客户端认证"),
                                ("New user connection", "用户连接"),
                                ("Connect ack", "连接确认"),
                                ("MSG_DATA", "数据消息"),
                                ("MSG_CONNECT", "连接请求"),
                                ("No tunnel for public port", "无隧道"),
                                ("tunnel closing", "隧道关闭"),
                            ]
                            
                            for keyword, desc in keywords:
                                count = content.count(keyword)
                                if count > 0:
                                    log(f"  {desc}: {count} 次")
                            
                            if "Data forwarded to tunnel" not in content:
                                log("  ⚠ 没有数据转发!", "WARN")
                            
                    except Exception as e:
                        log(f"  读取日志失败: {e}", "WARN")
        
        log("")
        log("测试完成!")
        
    except KeyboardInterrupt:
        log("测试被中断")
    finally:
        # 清理所有进程
        log("清理进程...")
        for name, proc in reversed(processes):
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except:
                    proc.kill()
                log(f"  停止 {name}")
        
        # 重新打开并关闭日志文件以确保刷新
        for log_file in [server_log, client_log]:
            if not log_file.closed:
                log_file.close()

if __name__ == "__main__":
    main()
