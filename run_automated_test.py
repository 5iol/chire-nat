# -*- coding: utf-8 -*-
"""
ChireNat 自动化测试脚本
测试流程：
1. 启动本地 HTTP 服务器 (3000端口)
2. 启动 nat_client 连接远程服务器
3. 通过 49.233.35.209:8888 测试端口转发
4. 记录日志和结果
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

# 配置参数
SERVER_PUBLIC_IP = "49.233.35.209"
SERVER_PUBLIC_PORT = 8888  # 映射的公网端口
LOCAL_TEST_PORT = 3000    # 本地测试端口
CLIENT_BIN = r"G:\WorkSpace\ChireNat\bin\nat_client.exe"
CLIENT_CONFIG = r"G:\WorkSpace\ChireNat\client\config.ini"
SERVER_CONFIG = r"G:\WorkSpace\ChireNat\src\server\config.ini"
PYTHON = "python3"
PROJECT_DIR = r"G:\WorkSpace\ChireNat"

# 日志目录
LOG_DIR = os.path.join(PROJECT_DIR, "test_logs")
os.makedirs(LOG_DIR, exist_ok=True)

class ChireNatTester:
    """ChireNat 自动化测试器"""
    
    def __init__(self):
        self.http_server_process = None
        self.client_process = None
        self.test_results = []
        self.start_time = None
    
    def log(self, message, level="INFO"):
        """记录测试日志"""
        timestamp = time.strftime("%Y-%m-%d %H:%M:%S")
        log_msg = f"[{timestamp}][Test][{level}] {message}"
        print(log_msg, flush=True)
        
        # 写入测试日志文件
        log_file = os.path.join(LOG_DIR, "test_run.log")
        with open(log_file, "a", encoding="utf-8") as f:
            f.write(log_msg + "\n")
    
    def step1_start_http_server(self):
        """步骤1: 启动本地 HTTP 测试服务器"""
        self.log("Step 1: 启动本地 HTTP 测试服务器...")
        
        test_server_script = os.path.join(PROJECT_DIR, "test_http_server.py")
        cmd = [PYTHON, test_server_script]
        
        self.http_server_process = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP
        )
        
        # 等待服务器启动
        time.sleep(2)
        
        # 测试本地服务器
        try:
            resp = urllib.request.urlopen(f"http://localhost:{LOCAL_TEST_PORT}/health", timeout=5)
            if resp.status == 200:
                self.log(f"本地 HTTP 服务器启动成功 (端口 {LOCAL_TEST_PORT})")
                return True
        except Exception as e:
            self.log(f"本地 HTTP 服务器启动失败: {e}", "ERROR")
            return False
        
        return False
    
    def step2_start_client(self):
        """步骤2: 启动 nat_client 客户端"""
        self.log("Step 2: 启动 nat_client 客户端...")
        
        if not os.path.exists(CLIENT_BIN):
            self.log(f"客户端可执行文件不存在: {CLIENT_BIN}", "ERROR")
            return False
        
        cmd = [CLIENT_BIN, CLIENT_CONFIG]
        
        self.client_process = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP
        )
        
        # 等待客户端连接 (SSL握手 + 认证)
        self.log("等待客户端连接服务器 (5秒)...")
        time.sleep(5)
        
        if self.client_process.poll() is not None:
            self.log("客户端已退出，连接可能失败！", "ERROR")
            self._read_process_output(self.client_process, "client_output.log")
            return False
        
        self.log("客户端启动成功，正在连接服务器...")
        return True
    
    def step3_test_port_forwarding(self):
        """步骤3: 测试端口转发 (通过公网8888访问本地3000)"""
        self.log("Step 3: 测试端口转发...")
        self.log(f"测试 URL: http://{SERVER_PUBLIC_IP}:{SERVER_PUBLIC_PORT}/test")
        
        test_urls = [
            f"http://{SERVER_PUBLIC_IP}:{SERVER_PUBLIC_PORT}/",
            f"http://{SERVER_PUBLIC_IP}:{SERVER_PUBLIC_PORT}/test",
            f"http://{SERVER_PUBLIC_IP}:{SERVER_PUBLIC_PORT}/health",
        ]
        
        results = []
        
        for url in test_urls:
            result = {
                "url": url,
                "success": False,
                "status_code": None,
                "response_time": None,
                "response_data": None,
                "error": None
            }
            
            try:
                start_time = time.time()
                req = urllib.request.Request(
                    url,
                    headers={"User-Agent": "ChireNat-Test/1.0", "Accept": "application/json"}
                )
                resp = urllib.request.urlopen(req, timeout=15)
                elapsed = time.time() - start_time
                
                data = resp.read().decode("utf-8")
                
                result["success"] = True
                result["status_code"] = resp.status
                result["response_time"] = round(elapsed, 3)
                result["response_data"] = data[:500]
                
                self.log(f"✓ 成功: {url}")
                self.log(f"  状态码: {resp.status}, 耗时: {elapsed:.3f}s")
                self.log(f"  响应: {data[:100]}")
                
            except urllib.error.HTTPError as e:
                elapsed = time.time() - start_time
                result["status_code"] = e.code
                result["error"] = f"HTTP {e.code}"
                self.log(f"✗ HTTP 错误: {url} -> {e.code}", "WARN")
                
            except urllib.error.URLError as e:
                result["error"] = str(e)
                self.log(f"✗ 连接错误: {url} -> {e}", "ERROR")
                
            except Exception as e:
                result["error"] = str(e)
                self.log(f"✗ 异常: {url} -> {e}", "ERROR")
            
            results.append(result)
            time.sleep(0.5)
        
        # 计算统计
        success_count = sum(1 for r in results if r["success"])
        total_count = len(results)
        avg_time = sum(r["response_time"] for r in results if r["response_time"]) / max(success_count, 1)
        
        summary = {
            "total": total_count,
            "success": success_count,
            "failed": total_count - success_count,
            "avg_response_time": round(avg_time, 3),
            "results": results
        }
        
        self.log(f"测试结果: {success_count}/{total_count} 成功, 平均耗时: {avg_time:.3f}s")
        self.test_results = results
        
        return summary
    
    def step4_test_concurrent_requests(self):
        """步骤4: 测试并发请求"""
        self.log("Step 4: 测试并发请求...")
        
        import concurrent.futures
        
        url = f"http://{SERVER_PUBLIC_IP}:{SERVER_PUBLIC_PORT}/test"
        
        def make_request(i):
            try:
                start = time.time()
                resp = urllib.request.urlopen(url, timeout=15)
                elapsed = time.time() - start
                return {"id": i, "success": True, "time": elapsed}
            except Exception as e:
                return {"id": i, "success": False, "error": str(e)}
        
        num_requests = 10
        self.log(f"发送 {num_requests} 个并发请求...")
        
        with concurrent.futures.ThreadPoolExecutor(max_workers=5) as executor:
            futures = [executor.submit(make_request, i) for i in range(num_requests)]
            results = [f.result() for f in concurrent.futures.as_completed(futures)]
        
        success_count = sum(1 for r in results if r["success"])
        avg_time = sum(r["time"] for r in results if r["success"]) / max(success_count, 1)
        
        self.log(f"并发测试结果: {success_count}/{num_requests} 成功")
        self.log(f"平均响应时间: {avg_time:.3f}s")
        
        return {
            "total": num_requests,
            "success": success_count,
            "avg_time": round(avg_time, 3)
        }
    
    def step5_check_logs(self):
        """步骤5: 检查日志并分析"""
        self.log("Step 5: 检查日志...")
        
        log_dir = os.path.join(PROJECT_DIR, "bin", "log")
        if not os.path.exists(log_dir):
            log_dir = os.path.join(PROJECT_DIR, "log")
        
        self.log(f"检查日志目录: {log_dir}")
        
        issues = []
        
        if os.path.exists(log_dir):
            files = sorted([f for f in os.listdir(log_dir) if f.endswith(".log")], reverse=True)
            
            for log_file in files[:3]:  # 检查最近3个日志文件
                log_path = os.path.join(log_dir, log_file)
                self.log(f"分析日志文件: {log_file}")
                
                try:
                    with open(log_path, "r", encoding="utf-8", errors="ignore") as f:
                        content = f.read()
                    
                    # 检查关键问题
                    if "Authentication timeout" in content:
                        issues.append("认证超时 (Authentication timeout)")
                    if "tunnel invalid" in content:
                        issues.append("隧道无效 (tunnel invalid)")
                    if "active_workers" in content and "decrement" in content:
                        issues.append("工作线程计数器问题 (active_workers)")
                    if "SSL read would block" in content:
                        self.log("  注意: SSL 阻塞读取 (可能正常)", "WARN")
                    if "Data forwarded to tunnel" in content:
                        self.log("  ✓ 数据转发正常")
                    
                    # 统计关键事件
                    forward_count = content.count("Data forwarded to tunnel")
                    auth_success = content.count("Client authenticated")
                    auth_ack = content.count("Sending auth ack")
                    connect_ack = content.count("Connect ack")
                    
                    self.log(f"  数据转发次数: {forward_count}")
                    self.log(f"  认证成功次数: {auth_success}")
                    self.log(f"  认证确认次数: {auth_ack}")
                    self.log(f"  连接确认次数: {connect_ack}")
                    
                except Exception as e:
                    self.log(f"  读取日志失败: {e}", "ERROR")
        
        if issues:
            self.log(f"发现问题: {issues}", "ERROR")
        else:
            self.log("日志检查完成，未发现明显问题 ✓")
        
        return issues
    
    def step6_cleanup(self):
        """步骤6: 清理资源"""
        self.log("Step 6: 清理资源...")
        
        # 终止 HTTP 服务器
        if self.http_server_process and self.http_server_process.poll() is None:
            self.http_server_process.terminate()
            try:
                self.http_server_process.wait(timeout=3)
            except:
                self.http_server_process.kill()
            self.log("HTTP 服务器已停止")
        
        # 终止客户端
        if self.client_process and self.client_process.poll() is None:
            self.client_process.terminate()
            try:
                self.client_process.wait(timeout=3)
            except:
                self.client_process.kill()
            self.log("客户端已停止")
    
    def _read_process_output(self, process, filename):
        """读取进程输出"""
        try:
            output = process.stdout.read().decode("utf-8", errors="ignore")
            output_file = os.path.join(LOG_DIR, filename)
            with open(output_file, "w", encoding="utf-8") as f:
                f.write(output)
            self.log(f"进程输出已保存到 {output_file}")
        except Exception as e:
            self.log(f"读取进程输出失败: {e}", "WARN")
    
    def run_full_test(self):
        """运行完整测试流程"""
        self.start_time = time.time()
        self.log("=" * 60)
        self.log("ChireNat 自动化测试开始")
        self.log(f"测试时间: {time.strftime('%Y-%m-%d %H:%M:%S')}")
        self.log("=" * 60)
        
        test_summary = {
            "start_time": time.strftime("%Y-%m-%d %H:%M:%S"),
            "steps": {}
        }
        
        try:
            # Step 1: 启动 HTTP 服务器
            if not self.step1_start_http_server():
                test_summary["steps"]["step1"] = "FAILED"
                return test_summary
            test_summary["steps"]["step1"] = "PASSED"
            
            # Step 2: 启动客户端
            if not self.step2_start_client():
                test_summary["steps"]["step2"] = "FAILED"
                self._save_results(test_summary)
                return test_summary
            test_summary["steps"]["step2"] = "PASSED"
            
            # Step 3: 测试端口转发
            forwarding_result = self.step3_test_port_forwarding()
            test_summary["steps"]["step3"] = forwarding_result
            
            # Step 4: 测试并发请求
            concurrent_result = self.step4_test_concurrent_requests()
            test_summary["steps"]["step4"] = concurrent_result
            
            # Step 5: 检查日志
            issues = self.step5_check_logs()
            test_summary["steps"]["step5"] = {
                "issues_found": issues,
                "status": "ISSUES_FOUND" if issues else "PASSED"
            }
            
            # 总结
            elapsed = time.time() - self.start_time
            self.log("=" * 60)
            self.log(f"测试完成! 总耗时: {elapsed:.1f}s")
            self.log("=" * 60)
            
            overall_success = (
                forwarding_result.get("success", 0) > 0 and
                len(issues) == 0
            )
            
            test_summary["overall_status"] = "PASSED" if overall_success else "ISSUES_FOUND"
            test_summary["elapsed"] = round(elapsed, 1)
            
            if not overall_success:
                self.log("⚠ 测试未完全通过，请检查日志和问题清单")
            else:
                self.log("✓ 所有测试通过!")
                
        except Exception as e:
            self.log(f"测试异常: {e}", "ERROR")
            import traceback
            traceback.print_exc()
            test_summary["error"] = str(e)
            test_summary["overall_status"] = "ERROR"
            
        finally:
            # Step 6: 清理
            self.step6_cleanup()
        
        self._save_results(test_summary)
        return test_summary
    
    def _save_results(self, summary):
        """保存测试结果"""
        result_file = os.path.join(LOG_DIR, "test_result.json")
        with open(result_file, "w", encoding="utf-8") as f:
            json.dump(summary, f, ensure_ascii=False, indent=2)
        self.log(f"测试结果已保存到 {result_file}")

def main():
    """主函数"""
    print("=" * 60)
    print("ChireNat 自动化测试工具")
    print(f"测试端口: {SERVER_PUBLIC_IP}:{SERVER_PUBLIC_PORT} -> localhost:{LOCAL_TEST_PORT}")
    print("=" * 60)
    print()
    
    tester = ChireNatTester()
    
    try:
        summary = tester.run_full_test()
        
        # 输出最终结果
        print()
        print("=" * 60)
        print("测试结果汇总")
        print("=" * 60)
        print(f"总体状态: {summary.get('overall_status', 'UNKNOWN')}")
        print(f"耗时: {summary.get('elapsed', 'N/A')}s")
        
        steps = summary.get("steps", {})
        for step_name, step_result in steps.items():
            if isinstance(step_result, dict):
                status = step_result.get("status", step_result.get("overall_status", "UNKNOWN"))
                print(f"  {step_name}: {status}")
            else:
                print(f"  {step_name}: {step_result}")
                
    except KeyboardInterrupt:
        print("\n测试被用户中断")
    except Exception as e:
        print(f"\n测试失败: {e}")
        import traceback
        traceback.print_exc()
    finally:
        tester.step6_cleanup()

if __name__ == "__main__":
    main()
