import subprocess
import time
import urllib.request
import os

# 启动 HTTP 服务器
print("启动 HTTP 服务器...")
server_proc = subprocess.Popen(
    ["python", r"G:\WorkSpace\ChireNat\test_http_server.py"],
    stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT
)

time.sleep(2)

# 测试
try:
    resp = urllib.request.urlopen("http://127.0.0.1:3000/test", timeout=3)
    print(f"状态: {resp.status}")
    print(f"响应: {resp.read().decode()}")
except Exception as e:
    print(f"错误: {e}")
    # 读取服务器输出
    import sys
    server_proc.terminate()
    out = server_proc.stdout.read().decode(errors='ignore')
    print(f"服务器输出: {out[:500]}")

server_proc.terminate()
server_proc.wait()
