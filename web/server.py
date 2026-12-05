#!/usr/bin/env python3
"""
ChireNat Web 前端静态文件服务器
"""
import http.server
import socketserver
import webbrowser
import os

PORT = 8080
WEB_DIR = os.path.dirname(os.path.abspath(__file__))

class WebServer(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=WEB_DIR, **kwargs)
    
    def end_headers(self):
        self.send_header('Cache-Control', 'no-store, no-cache, must-revalidate')
        super().end_headers()

if __name__ == '__main__':
    with socketserver.TCPServer(("", PORT), WebServer) as httpd:
        print("=" * 60)
        print("ChireNat Web 管理后台")
        print("=" * 60)
        print(f"访问地址: http://localhost:{PORT}")
        print("按 Ctrl+C 停止服务器")
        print("=" * 60)
        
        try:
            webbrowser.open(f"http://localhost:{PORT}")
        except:
            pass
        
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\n服务器已停止")
            httpd.server_close()