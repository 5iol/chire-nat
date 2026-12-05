import subprocess
import time
import urllib.request
import json

# 启动 HTTP 服务器
print("启动 HTTP 服务器...")
server_proc = subprocess.Popen(
    ["python", r"G:\WorkSpace\ChireNat\test_http_server.py"],
    stdout=subprocess.PIPE,
    stderr=subprocess.STDOUT
)

# 等待启动
time.sleep(2)

# 测试
try:
    resp = urllib.request.urlopen("http://localhost:3000/health", timeout=5)
    print(f"状态码: {resp.status}")
    print(f"响应: {resp.read().decode()}")
except Exception as e:
    print(f"错误: {e}")

# 清理
server_proc.terminate()
server_proc.wait()
