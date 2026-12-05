#!/usr/bin/env python3
"""简单的 HTTP 测试服务器 - 用于测试端口转发"""
import http.server
import json
import time
import sys
import signal
import threading

class TestHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        try:
            response = json.dumps({
                "status": "ok",
                "message": "ChireNat Test Server",
                "path": self.path,
                "time": time.strftime("%H:%M:%S"),
                "server_info": "Python HTTP Server on port 3000"
            })

            self.send_response(200)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(response)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(response.encode("utf-8"))

            sys.stderr.write(f"[TestServer] GET {self.path} -> 200 OK, {len(response)} bytes\n")
        except Exception as e:
            sys.stderr.write(f"[TestServer] Error handling {self.path}: {e}\n")
            import traceback
            traceback.print_exc()

    def do_POST(self):
        try:
            content_length = int(self.headers.get("Content-Length", 0))
            body = self.rfile.read(content_length) if content_length > 0 else b""

            response = json.dumps({
                "status": "ok",
                "message": "POST received",
                "path": self.path,
                "body_size": len(body),
                "time": time.strftime("%H:%M:%S")
            })

            self.send_response(200)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(response)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(response.encode("utf-8"))

            sys.stderr.write(f"[TestServer] POST {self.path} -> 200 OK, {len(response)} bytes\n")
        except Exception as e:
            sys.stderr.write(f"[TestServer] Error handling POST {self.path}: {e}\n")

    def log_message(self, format, *args):
        pass  # 抑制默认日志输出

def main():
    port = 3000
    if len(sys.argv) > 1:
        port = int(sys.argv[1])

    server = http.server.HTTPServer(("127.0.0.1", port), TestHandler)
    server.timeout = 5
    server.allow_reuse_address = True

    sys.stderr.write(f"[TestServer] Starting HTTP server on 127.0.0.1:{port}\n")
    sys.stderr.flush()

    def signal_handler(sig, frame):
        sys.stderr.write(f"\n[TestServer] Received signal {sig}, shutting down...\n")
        server.shutdown()
        sys.exit(0)

    signal.signal(signal.SIGINT, signal_handler)
    signal.signal(signal.SIGTERM, signal_handler)

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        sys.stderr.write("[TestServer] Server stopped\n")

if __name__ == "__main__":
    main()
