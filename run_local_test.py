# -*- coding: utf-8 -*-
"""
ChireNat 本地集成测试脚本
在本机启动完整服务环境进行测试：
  - nat_server (监听 9000)
  - nat_client (连接 127.0.0.1:9000)
  - HTTP 测试服务器 (监听 3000)
  - 测试访问 http://127.0.0.1:8888 转发到 3000
"""
import subprocess
import threading
import time
import os
import sys
import json
import urllib.request
import urllib.error
import signal
import shutil

# ============ 配置 ============
PROJECT_DIR = r"G:\WorkSpace\ChireNat"
BIN_DIR = os.path.join(PROJECT_DIR, "bin")
LOG_DIR = os.path.join(PROJECT_DIR, "test_logs")
os.makedirs(LOG_DIR, exist_ok=True)

SERVER_BIN = os.path.join(BIN_DIR, "nat_server.exe")
CLIENT_BIN = os.path.join(BIN_DIR, "nat_client.exe")
SERVER_CONFIG = os.path.join(BIN_DIR, "config.ini")
CLIENT_CONFIG = os.path.join(PROJECT_DIR, "client", "config.ini")
HTTP_SERVER_SCRIPT = os.path.join(PROJECT_DIR, "test_http_server.py")

SERVER_CTRL_PORT = 9000   # 服务端监听端口
MAPPED_PUBLIC_PORT = 8888  # 映射公网端口
LOCAL_TEST_PORT = 3000    # 本地测试端口

PYTHON = "python"

# ============ 进程管理 ============
class ProcessManager:
    """进程管理器"""
    
    def __init__(self):
        self.processes = []
        self.log_file = os.path.join(LOG_DIR, "test_run.log")
        self._setup_logging()
    
    def _setup_logging(self):
        """初始化日志"""
        with open(self.log_file, "w", encoding="utf-8") as f:
            f.write(f"# ChireNat 本地集成测试日志\n")
            f.write(f"# 开始时间: {time.strftime('%Y-%m-%d %H:%M:%S')}\n\n")
    
    def log(self, message, level="INFO"):
        """记录日志"""
        timestamp = time.strftime("%Y-%m-%d %H:%M:%S")
        log_msg = f"[{timestamp}][{level}] {message}"
        print(log_msg, flush=True)
        with open(self.log_file, "a", encoding="utf-8") as f:
            f.write(log_msg + "\n")
    
    def start_process(self, cmd, name, cwd=None, log_stdout=True):
        """启动进程并捕获输出"""
        self.log(f"启动 {name}: {' '.join(cmd)}")
        
        stdout_file = open(os.path.join(LOG_DIR, f"{name}_stdout.log"), "w", encoding="utf-8")
        stderr_file = open(os.path.join(LOG_DIR, f"{name}_stderr.log"), "w", encoding="utf-8")
        
        try:
            process = subprocess.Popen(
                cmd,
                cwd=cwd,
                stdout=stdout_file if log_stdout else subprocess.DEVNULL,
                stderr=stderr_file,
                creationflags=subprocess.CREATE_NEW_PROCESS_GROUP if os.name == 'nt' else 0
            )
            process._name = name
            process._stdout_file = stdout_file
            process._stderr_file = stderr_file
            
            self.processes.append(process)
            self.log(f"{name} 启动成功, PID={process.pid}")
            return process
        except Exception as e:
            self.log(f"{name} 启动失败: {e}", "ERROR")
            stdout_file.close()
            stderr_file.close()
            return None
    
    def stop_all(self):
        """停止所有进程"""
        self.log("清理所有进程...", "WARN")
        for process in reversed(self.processes):
            try:
                if process.poll() is None:
                    process.terminate()
                    try:
                        process.wait(timeout=3)
                    except:
                        process.kill()
                    self.log(f"停止 {process._name} (PID={process.pid})")
            except Exception as e:
                self.log(f"停止进程失败: {e}", "ERROR")
            finally:
                if hasattr(process, '_stdout_file'):
                    process._stdout_file.close()
                if hasattr(process, '_stderr_file'):
                    process._stderr_file.close()
        self.processes.clear()
    
    def check_alive(self, name):
        """检查指定名称的进程是否存活"""
        for process in self.processes:
            if process._name == name:
                alive = process.poll() is None
                if not alive:
                    self.log(f"{name} 已退出! 返回码={process.poll()}", "ERROR")
                return alive
        return False
    
    def read_output(self, name, lines=30):
        """读取进程输出日志"""
        for process in self.processes:
            if process._name == name:
                stdout_log = os.path.join(LOG_DIR, f"{name}_stdout.log")
                if os.path.exists(stdout_log):
                    try:
                        with open(stdout_log, "r", encoding="utf-8", errors="ignore") as f:
                            content = f.readlines()
                            return "".join(content[-lines:])
                    except:
                        pass
        return ""


# ============ 测试类 ============
class LocalIntegrationTest:
    """本地集成测试"""
    
    def __init__(self):
        self.pm = ProcessManager()
        self.results = []
        self.start_time = None
    
    def setup(self):
        """测试前准备"""
        self.pm.log("=" * 60)
        self.pm.log("ChireNat 本地集成测试")
        self.pm.log("=" * 60)
        self.pm.log(f"项目目录: {PROJECT_DIR}")
        self.pm.log(f"Bin目录: {BIN_DIR}")
        self.pm.log("")
        
        # 检查必要文件
        for path, name in [
            (SERVER_BIN, "nat_server.exe"),
            (CLIENT_BIN, "nat_client.exe"),
            (SERVER_CONFIG, "服务端 config.ini"),
            (CLIENT_CONFIG, "客户端 config.ini"),
            (HTTP_SERVER_SCRIPT, "HTTP测试服务器脚本"),
        ]:
            if not os.path.exists(path):
                self.pm.log(f"缺少必要文件: {name} ({path})", "ERROR")
                return False
        
        self.pm.log("✓ 必要文件检查通过")
        
        # 确保 bin 目录有证书
        cert_src = os.path.join(PROJECT_DIR, "certs")
        cert_dst = os.path.join(BIN_DIR, "certs")
        if os.path.exists(cert_src):
            if not os.path.exists(cert_dst):
                shutil.copytree(cert_src, cert_dst)
                self.pm.log(f"复制证书到 {cert_dst}")
        
        return True
    
    def step1_start_http_server(self):
        """步骤1: 启动本地 HTTP 测试服务器"""
        self.pm.log("")
        self.pm.log("Step 1: 启动 HTTP 测试服务器 (端口 3000)")
        self.pm.log("-" * 40)
        
        process = self.pm.start_process(
            [PYTHON, HTTP_SERVER_SCRIPT],
            "http_server"
        )
        
        if not process:
            return False
        
        # 等待启动
        time.sleep(2)
        
        # 验证服务器
        try:
            resp = urllib.request.urlopen(f"http://localhost:{LOCAL_TEST_PORT}/health", timeout=5)
            if resp.status == 200:
                data = json.loads(resp.read())
                self.pm.log(f"✓ HTTP 服务器运行正常: {data}")
                return True
        except Exception as e:
            self.pm.log(f"✗ HTTP 服务器验证失败: {e}", "ERROR")
        
        return False
    
    def step2_start_server(self):
        """步骤2: 启动 nat_server"""
        self.pm.log("")
        self.pm.log("Step 2: 启动 nat_server (端口 9000)")
        self.pm.log("-" * 40)
        
        process = self.pm.start_process(
            [SERVER_BIN, SERVER_CONFIG],
            "nat_server",
            cwd=BIN_DIR
        )
        
        if not process:
            return False
        
        # 等待启动
        time.sleep(3)
        
        if not self.pm.check_alive("nat_server"):
            self.pm.log("✗ nat_server 启动后立即退出!", "ERROR")
            output = self.pm.read_output("nat_server", 20)
            self.pm.log(f"输出: {output[:500]}", "ERROR")
            return False
        
        self.pm.log("✓ nat_server 启动成功")
        return True
    
    def step3_start_client(self):
        """步骤3: 启动 nat_client"""
        self.pm.log("")
        self.pm.log("Step 3: 启动 nat_client (连接 127.0.0.1:9000)")
        self.pm.log("-" * 40)
        
        # 修改客户端配置为本地连接
        self._prepare_client_config()
        
        process = self.pm.start_process(
            [CLIENT_BIN, CLIENT_CONFIG],
            "nat_client",
            cwd=os.path.dirname(CLIENT_CONFIG)
        )
        
        if not process:
            return False
        
        # 等待连接 (SSL握手 + 认证)
        self.pm.log("等待客户端连接服务器 (8秒)...")
        time.sleep(8)
        
        if not self.pm.check_alive("nat_client"):
            self.pm.log("✗ nat_client 启动后立即退出!", "ERROR")
            output = self.pm.read_output("nat_client", 30)
            self.pm.log(f"输出: {output[:1000]}", "ERROR")
            return False
        
        # 检查客户端日志
        output = self.pm.read_output("nat_client", 50)
        if "Authentication sent to server" in output:
            self.pm.log("✓ 客户端已发送认证消息")
        if "Authentication successful" in output or "Password authentication successful" in output:
            self.pm.log("✓ 客户端认证成功!")
        elif "Authentication failed" in output:
            self.pm.log("✗ 客户端认证失败!", "ERROR")
            return False
        elif "Authentication timeout" in output:
            self.pm.log("✗ 客户端认证超时!", "ERROR")
            return False
        
        return True
    
    def _prepare_client_config(self):
        """准备客户端配置"""
        config_content = f"""# ChireNat 客户端配置文件 - 本地测试

[LogConfig]
log_enable=1
log_level=INFO
log_path=./log/

# 服务器地址 - 本地测试
SERVER_IP = 127.0.0.1
SERVER_CTRL_PORT = {SERVER_CTRL_PORT}

# 密码认证
PASSWORD = chirenat_pass

# 工作线程数
WORKER_THREADS = 8

# 缓冲区大小
BUF_SIZE = 65536

# 心跳间隔
HEARTBEAT_INTERVAL = 3
HEARTBEAT_TIMEOUT = 10

# SSL证书
CERT_FILE = certs/server.crt
KEY_FILE = certs/server.key

# 端口映射 - 本地测试
MAPPING = {MAPPED_PUBLIC_PORT}:{LOCAL_TEST_PORT}:120
"""
        with open(CLIENT_CONFIG, "w", encoding="utf-8") as f:
            f.write(config_content)
        self.pm.log(f"✓ 客户端配置已更新: SERVER_IP=127.0.0.1, PORT={SERVER_CTRL_PORT}")
    
    def step4_test_forwarding(self):
        """步骤4: 测试端口转发"""
        self.pm.log("")
        self.pm.log(f"Step 4: 测试端口转发 (127.0.0.1:{MAPPED_PUBLIC_PORT} -> localhost:{LOCAL_TEST_PORT})")
        self.pm.log("-" * 40)
        
        test_urls = [
            f"http://127.0.0.1:{MAPPED_PUBLIC_PORT}/",
            f"http://127.0.0.1:{MAPPED_PUBLIC_PORT}/test",
            f"http://127.0.0.1:{MAPPED_PUBLIC_PORT}/health",
        ]
        
        results = []
        success_count = 0
        
        for url in test_urls:
            result = {"url": url, "success": False, "status": None, "time": None, "error": None}
            
            try:
                start = time.time()
                req = urllib.request.Request(
                    url,
                    headers={"User-Agent": "ChireNat-LocalTest/1.0"}
                )
                resp = urllib.request.urlopen(req, timeout=15)
                elapsed = time.time() - start
                data = resp.read().decode("utf-8")
                
                result["success"] = True
                result["status"] = resp.status
                result["time"] = round(elapsed, 3)
                result["data_preview"] = data[:200]
                success_count += 1
                
                self.pm.log(f"✓ {url} -> {resp.status} ({elapsed:.3f}s)")
                self.pm.log(f"  响应: {data[:150]}")
                
            except urllib.error.HTTPError as e:
                result["status"] = e.code
                result["error"] = f"HTTP {e.code}"
                self.pm.log(f"✗ {url} -> HTTP {e.code}", "WARN")
                
            except urllib.error.URLError as e:
                result["error"] = str(e.reason)
                self.pm.log(f"✗ {url} -> 连接失败: {e.reason}", "ERROR")
                
            except Exception as e:
                result["error"] = str(e)
                self.pm.log(f"✗ {url} -> 异常: {e}", "ERROR")
            
            results.append(result)
            time.sleep(0.3)
        
        # 统计
        avg_time = sum(r["time"] for r in results if r["success"]) / max(success_count, 1)
        summary = {
            "total": len(results),
            "success": success_count,
            "failed": len(results) - success_count,
            "avg_time": round(avg_time, 3),
            "results": results
        }
        
        self.pm.log(f"测试结果: {success_count}/{len(results)} 成功, 平均 {avg_time:.3f}s")
        return summary
    
    def step5_test_concurrent(self):
        """步骤5: 测试并发请求"""
        self.pm.log("")
        self.pm.log("Step 5: 测试并发请求 (10个请求)")
        self.pm.log("-" * 40)
        
        import concurrent.futures
        
        url = f"http://127.0.0.1:{MAPPED_PUBLIC_PORT}/test"
        
        def make_request(i):
            try:
                start = time.time()
                resp = urllib.request.urlopen(url, timeout=15)
                elapsed = time.time() - start
                return {"id": i, "success": True, "time": round(elapsed, 3)}
            except Exception as e:
                return {"id": i, "success": False, "error": str(e)}
        
        with concurrent.futures.ThreadPoolExecutor(max_workers=5) as executor:
            futures = [executor.submit(make_request, i) for i in range(10)]
            results = [f.result() for f in concurrent.futures.as_completed(futures)]
        
        success = [r for r in results if r["success"]]
        avg_time = sum(r["time"] for r in success) / max(len(success), 1)
        
        self.pm.log(f"并发测试: {len(success)}/10 成功, 平均 {avg_time:.3f}s")
        return {"total": 10, "success": len(success), "avg_time": round(avg_time, 3)}
    
    def step6_analyze_logs(self):
        """步骤6: 分析日志"""
        self.pm.log("")
        self.pm.log("Step 6: 分析服务端和客户端日志")
        self.pm.log("-" * 40)
        
        issues = []
        
        # 检查服务端日志
        server_log = self.pm.read_output("nat_server", 200)
        if server_log:
            self.pm.log("【服务端日志关键信息】")
            
            checks = [
                ("Data forwarded to tunnel", "数据转发"),
                ("Client authenticated", "客户端认证"),
                ("Connect ack", "连接确认"),
                ("SSL handshake completed", "SSL握手"),
                ("Binding port mappings", "端口映射绑定"),
            ]
            
            for keyword, desc in checks:
                count = server_log.count(keyword)
                status = "✓" if count > 0 else "✗"
                self.pm.log(f"  {status} {desc}: {count} 次")
            
            # 检查错误
            error_patterns = [
                ("Authentication timeout", "认证超时"),
                ("tunnel invalid", "隧道无效"),
                ("SSL read error", "SSL读取错误"),
                ("connect error", "连接错误"),
                ("crash", "崩溃"),
                ("exception", "异常"),
            ]
            
            for pattern, desc in error_patterns:
                if pattern.lower() in server_log.lower():
                    issues.append(f"服务端: {desc}")
                    self.pm.log(f"  ⚠ {desc} (可能的BUG)", "WARN")
        
        # 检查客户端日志
        client_log = self.pm.read_output("nat_client", 200)
        if client_log:
            self.pm.log("")
            self.pm.log("【客户端日志关键信息】")
            
            checks = [
                ("SSL handshake completed", "SSL握手完成"),
                ("Authentication sent", "认证消息发送"),
                ("successful", "认证成功"),
                ("Server mapping", "服务端映射接收"),
                ("Connected to local service", "本地服务连接"),
                ("Data received from server", "服务器数据接收"),
            ]
            
            for keyword, desc in checks:
                count = client_log.count(keyword)
                status = "✓" if count > 0 else "✗"
                self.pm.log(f"  {status} {desc}: {count} 次")
            
            # 检查错误
            error_patterns = [
                ("disconnected", "连接断开"),
                ("timeout", "超时"),
                ("error", "错误"),
                ("fail", "失败"),
            ]
            
            for pattern, desc in error_patterns:
                if pattern.lower() in client_log.lower():
                    # 排除一些正常的日志
                    if "Heartbeat acknowledged" not in client_log:
                        pass
                    issues.append(f"客户端: {desc}")
                    self.pm.log(f"  ⚠ {desc}", "WARN")
        
        if issues:
            self.pm.log(f"发现 {len(issues)} 个问题:", "ERROR")
            for issue in issues:
                self.pm.log(f"  - {issue}", "ERROR")
        else:
            self.pm.log("✓ 未发现明显问题")
        
        return issues
    
    def run(self):
        """运行完整测试"""
        self.start_time = time.time()
        
        try:
            # Setup
            if not self.setup():
                return False
            
            # Step 1-5
            if not self.step1_start_http_server():
                return False
            
            if not self.step2_start_server():
                return False
            
            if not self.step3_start_client():
                return False
            
            # 等待数据转发建立
            self.pm.log("等待端口映射建立 (3秒)...")
            time.sleep(3)
            
            forwarding_result = self.step4_test_forwarding()
            self.results.append(("端口转发测试", forwarding_result))
            
            concurrent_result = self.step5_test_concurrent()
            self.results.append(("并发测试", concurrent_result))
            
            issues = self.step6_analyze_logs()
            
            # 总结
            elapsed = time.time() - self.start_time
            self.pm.log("")
            self.pm.log("=" * 60)
            self.pm.log(f"测试完成! 耗时: {elapsed:.1f}s")
            self.pm.log("=" * 60)
            
            all_success = (
                forwarding_result.get("success", 0) > 0 and
                len(issues) == 0
            )
            
            self._save_results(forwarding_result, concurrent_result, issues, elapsed)
            
            return all_success
            
        except Exception as e:
            self.pm.log(f"测试异常: {e}", "ERROR")
            import traceback
            traceback.print_exc()
            return False
        finally:
            self.pm.stop_all()
    
    def _save_results(self, forwarding, concurrent, issues, elapsed):
        """保存测试结果"""
        result = {
            "test_type": "local_integration",
            "timestamp": time.strftime("%Y-%m-%d %H:%M:%S"),
            "elapsed_seconds": round(elapsed, 1),
            "forwarding_test": forwarding,
            "concurrent_test": concurrent,
            "issues_found": issues,
        }
        
        result_file = os.path.join(LOG_DIR, "local_test_result.json")
        with open(result_file, "w", encoding="utf-8") as f:
            json.dump(result, f, ensure_ascii=False, indent=2)
        
        self.pm.log(f"测试结果已保存: {result_file}")


def main():
    print("=" * 60)
    print("ChireNat 本地集成测试")
    print("=" * 60)
    print(f"测试映射: 127.0.0.1:{MAPPED_PUBLIC_PORT} -> localhost:{LOCAL_TEST_PORT}")
    print("")
    
    tester = LocalIntegrationTest()
    
    try:
        success = tester.run()
        
        print("")
        print("=" * 60)
        print("最终结果")
        print("=" * 60)
        print(f"总体状态: {'✓ PASSED' if success else '✗ FAILED'}")
        print(f"详细日志: {os.path.join(LOG_DIR, 'test_run.log')}")
        print(f"测试结果: {os.path.join(LOG_DIR, 'local_test_result.json')}")
        
        return 0 if success else 1
        
    except KeyboardInterrupt:
        print("\n测试被用户中断")
        tester.pm.stop_all()
        return 1
    except Exception as e:
        print(f"\n测试失败: {e}")
        import traceback
        traceback.print_exc()
        tester.pm.stop_all()
        return 1


if __name__ == "__main__":
    sys.exit(main())
