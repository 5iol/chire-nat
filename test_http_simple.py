import http.server
import json
import time
import threading
import urllib.request

PORT = 3000

class TestHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        print(f"收到请求: {self.path}")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        resp = json.dumps({"status": "ok", "path": self.path, "time": time.strftime("%H:%M:%S")})
        self.wfile.write(resp.encode())
    
    def log_message(self, fmt, *args):
        print(f"[LOG] {fmt % args}")

# 启动服务器
server = http.server.HTTPServer(("127.0.0.1", PORT), TestHandler)
server.timeout = 2

# 在后台线程运行
def run_server():
    server.serve_forever()

t = threading.Thread(target=run_server, daemon=True)
t.start()
print(f"服务器已启动在端口 {PORT}")

# 等待
time.sleep(1)

# 测试
for path in ["/", "/health", "/test"]:
    try:
        url = f"http://127.0.0.1:{PORT}{path}"
        print(f"测试 {url}...")
        resp = urllib.request.urlopen(url, timeout=3)
        print(f"  状态: {resp.status}, 响应: {resp.read().decode()}")
    except Exception as e:
        print(f"  错误: {e}")

# 关闭
server.shutdown()
print("测试完成")
