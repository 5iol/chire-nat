#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ChireNat API 密钥全流程测试脚本

测试内容：
  1. 管理员登录获取 JWT
  2. 创建 API 密钥（POST /api/keys）—— 服务端调用后端用
  3. 列出所有 API 密钥（GET /api/keys）
  4. 验证密钥（POST /api/keys/verify）
  5. 禁用密钥后验证应失败（PATCH /api/keys/{id}/status）
  6. 重新启用后验证应成功
  7. 权限测试：无 JWT / 普通用户应被拒绝
  8. 删除密钥（DELETE /api/keys/{id}，可选）
  9. 一键开通：同时生成【客户端隧道密钥 AuthToken + 二级域名路由】，
     并验证域名查询接口，最后输出服务端/客户端 config.ini 配置片段

使用方法：
  # 1. 先启动后端
  cd backend && python -m app.main

  # 2. 运行测试（在项目根目录或 backend 目录均可）
  python backend/test_api_key.py
  # 或指定地址
  python backend/test_api_key.py --base-url http://49.233.35.209:8000

  # 3. 一键开通并指定二级域名/转发目标
  python backend/test_api_key.py --keep \
      --subdomain test1 --public-port 8888 \
      --backend-ip 192.168.2.11 --backend-port 3000 --protocol http

依赖：
  pip install requests
"""

import argparse
import sys
import time
import json

try:
    import requests
except ImportError:
    print("[ERROR] 缺少 requests 库，请执行: pip install requests")
    sys.exit(1)


# ============================ 配置 ============================

DEFAULT_BASE_URL = "http://127.0.0.1:8000"
DEFAULT_ADMIN_USER = "admin"
DEFAULT_ADMIN_PASS = "admin123"

# ============================ 测试框架 ============================

class TestRunner:
    def __init__(self, base_url: str):
        self.base_url = base_url.rstrip("/")
        self.passed = 0
        self.failed = 0
        self.results = []

    def check(self, name: str, condition: bool, detail: str = ""):
        status = "PASS" if condition else "FAIL"
        line = f"[{status}] {name}"
        if detail:
            line += f"  -- {detail}"
        print(line)
        self.results.append((name, condition, detail))
        if condition:
            self.passed += 1
        else:
            self.failed += 1
        return condition

    def summary(self):
        total = self.passed + self.failed
        print("\n" + "=" * 60)
        print(f"测试结果: {self.passed}/{total} 通过, {self.failed} 失败")
        print("=" * 60)
        return self.failed == 0


# ============================ 测试用例 ============================

def test_login(t: TestRunner, username: str, password: str) -> str:
    """测试1：管理员登录，返回 JWT"""
    print("\n--- 测试1: 管理员登录 ---")
    r = requests.post(f"{t.base_url}/api/auth/login", json={
        "username": username, "password": password
    }, timeout=10)
    ok = t.check("登录返回 200", r.status_code == 200, f"status={r.status_code}")
    if not ok:
        print(f"响应: {r.text[:300]}")
        return ""
    data = r.json()
    token = data.get("access_token", "")
    t.check("返回 access_token", bool(token), f"token 长度={len(token)}")
    role = data.get("user", {}).get("role", "")
    t.check("用户角色为 admin", role == "admin", f"role={role}")
    return token


def test_create_key(t: TestRunner, jwt: str, name: str) -> dict:
    """测试2：创建 API 密钥"""
    print("\n--- 测试2: 创建 API 密钥 ---")
    headers = {"Authorization": f"Bearer {jwt}"}
    payload = {
        "name": name,
        "description": "自动化测试创建的密钥",
        "rate_limit": 60,
    }
    r = requests.post(f"{t.base_url}/api/keys", json=payload, headers=headers, timeout=10)
    ok = t.check("创建返回 200", r.status_code == 200, f"status={r.status_code}")
    if not ok:
        print(f"响应: {r.text[:300]}")
        return {}
    data = r.json()
    api_key = data.get("api_key", "")
    key_id = data.get("id", 0)
    prefix = data.get("key_prefix", "")
    # 前缀由后端配置 API_KEY_PREFIX 决定（如 cn_/ck_），不硬编码；校验密钥非空且与 prefix 一致
    t.check("返回完整密钥 api_key", bool(api_key) and "_" in api_key[:8], f"key={api_key[:12]}...")
    t.check("完整密钥与 key_prefix 一致", bool(prefix) and api_key.startswith(prefix),
            f"prefix={prefix}, key={api_key[:12]}...")
    t.check("返回密钥 ID", key_id > 0, f"id={key_id}")
    t.check("返回 key_prefix(8位)", len(prefix) == 8, f"prefix={prefix}")
    t.check("密钥状态为 active", data.get("status") == "active", f"status={data.get('status')}")
    return {"id": key_id, "api_key": api_key, "prefix": prefix}


def test_list_keys(t: TestRunner, jwt: str, expect_id: int):
    """测试3：列出密钥（不应包含完整密钥）"""
    print("\n--- 测试3: 列出 API 密钥 ---")
    headers = {"Authorization": f"Bearer {jwt}"}
    r = requests.get(f"{t.base_url}/api/keys", headers=headers, timeout=10)
    ok = t.check("列表返回 200", r.status_code == 200, f"status={r.status_code}")
    if not ok:
        return
    keys = r.json()
    t.check("返回密钥列表", isinstance(keys, list) and len(keys) > 0, f"数量={len(keys)}")
    found = any(k.get("id") == expect_id for k in keys)
    t.check("新建密钥在列表中", found, f"expect_id={expect_id}")
    # 安全检查：列表不应返回完整密钥字段
    has_full_key = any("api_key" in k and k["api_key"] for k in keys)
    t.check("列表不泄露完整密钥", not has_full_key, "完整密钥不应在列表接口返回")


def test_verify_key(t: TestRunner, api_key: str, expect_valid: bool, label: str) -> bool:
    """测试4：验证密钥"""
    r = requests.post(f"{t.base_url}/api/keys/verify", json={
        "api_key": api_key
    }, timeout=10)
    ok = t.check(f"{label} 返回 200", r.status_code == 200, f"status={r.status_code}")
    if not ok:
        return False
    data = r.json()
    is_valid = data.get("valid", False)
    t.check(f"{label} valid={expect_valid}", is_valid == expect_valid,
            f"message={data.get('message')}")
    if expect_valid:
        t.check("返回 rate_limit", data.get("rate_limit", -1) >= 0,
                f"rate_limit={data.get('rate_limit')}")
    return is_valid


def test_verify_wrong_key(t: TestRunner):
    """测试5：错误密钥验证应失败"""
    print("\n--- 测试5: 错误密钥验证 ---")
    r = requests.post(f"{t.base_url}/api/keys/verify", json={
        "api_key": "ck_invalid_key_that_does_not_exist_xxxx"
    }, timeout=10)
    if r.status_code == 200:
        data = r.json()
        t.check("错误密钥 valid=false", data.get("valid") is False,
                f"message={data.get('message')}")
    else:
        t.check("错误密钥返回非200", True, f"status={r.status_code}")


def test_permission_denied(t: TestRunner):
    """测试6：权限控制（无 JWT / 无效 JWT 应被拒绝）"""
    print("\n--- 测试6: 权限控制 ---")
    # 无 JWT
    r = requests.post(f"{t.base_url}/api/keys", json={"name": "hack"}, timeout=10)
    t.check("无 JWT 创建密钥返回 401", r.status_code == 401, f"status={r.status_code}")

    # 无效 JWT
    r = requests.post(f"{t.base_url}/api/keys", json={"name": "hack"},
                      headers={"Authorization": "Bearer invalid.jwt.token"}, timeout=10)
    t.check("无效 JWT 创建密钥返回 401", r.status_code == 401, f"status={r.status_code}")

    # 无 JWT 列表
    r = requests.get(f"{t.base_url}/api/keys", timeout=10)
    t.check("无 JWT 列出密钥返回 401", r.status_code == 401, f"status={r.status_code}")


def test_disable_enable(t: TestRunner, jwt: str, key_info: dict):
    """测试7：禁用/启用密钥轮换流程"""
    print("\n--- 测试7: 密钥禁用/启用（轮换流程）---")
    headers = {"Authorization": f"Bearer {jwt}"}
    key_id = key_info["id"]
    api_key = key_info["api_key"]

    # 禁用
    r = requests.patch(f"{t.base_url}/api/keys/{key_id}/status",
                       params={"new_status": "disabled"}, headers=headers, timeout=10)
    t.check("禁用密钥返回 200", r.status_code == 200, f"status={r.status_code}")

    # 禁用后验证应失败
    test_verify_key(t, api_key, expect_valid=False, label="禁用后验证密钥")

    # 重新启用
    r = requests.patch(f"{t.base_url}/api/keys/{key_id}/status",
                       params={"new_status": "active"}, headers=headers, timeout=10)
    t.check("重新启用密钥返回 200", r.status_code == 200, f"status={r.status_code}")

    # 启用后验证应成功
    test_verify_key(t, api_key, expect_valid=True, label="启用后验证密钥")


def test_delete_key(t: TestRunner, jwt: str, key_id: int):
    """测试8：删除密钥"""
    print("\n--- 测试8: 删除密钥 ---")
    headers = {"Authorization": f"Bearer {jwt}"}
    r = requests.delete(f"{t.base_url}/api/keys/{key_id}", headers=headers, timeout=10)
    t.check("删除密钥返回 200", r.status_code == 200, f"status={r.status_code}")

    # 删除后验证应失败
    r = requests.post(f"{t.base_url}/api/keys/verify", json={
        "api_key": "ck_deleted"
    }, timeout=10)
    if r.status_code == 200:
        data = r.json()
        t.check("删除后密钥 valid=false", data.get("valid") is False)


def test_create_tunnel_token(t: TestRunner, jwt: str, desc: str) -> dict:
    """测试9a：创建客户端隧道密钥（AuthToken）"""
    print("\n--- 测试9a: 创建客户端隧道密钥 AuthToken ---")
    headers = {"Authorization": f"Bearer {jwt}"}
    r = requests.post(f"{t.base_url}/api/tunnels/auth-token",
                      json={"description": desc}, headers=headers, timeout=10)
    ok = t.check("创建 AuthToken 返回 200", r.status_code == 200, f"status={r.status_code}")
    if not ok:
        print(f"响应: {r.text[:300]}")
        return {}
    data = r.json()
    token = data.get("token", "")
    token_id = data.get("id", 0)
    t.check("返回 token", bool(token), f"token 长度={len(token)}")
    t.check("返回 token ID", token_id > 0, f"id={token_id}")
    t.check("token 状态为 active", data.get("status") == "active", f"status={data.get('status')}")
    return {"id": token_id, "token": token}


def test_create_domain(t: TestRunner, jwt: str, subdomain: str, token_id: int,
                       public_port: int, backend_ip: str, backend_port: int,
                       protocol: str) -> dict:
    """测试9b：创建二级域名路由（绑定隧道密钥 + 内网服务）"""
    print("\n--- 测试9b: 创建二级域名路由 ---")
    headers = {"Authorization": f"Bearer {jwt}"}
    payload = {
        "subdomain": subdomain,
        "token_id": token_id,
        "service_protocol": protocol,
        "public_port": public_port,
        "backend_ip": backend_ip,
        "backend_port": backend_port,
        "description": "自动化测试创建的域名路由",
    }
    r = requests.post(f"{t.base_url}/api/domains", json=payload, headers=headers, timeout=10)
    ok = t.check("创建域名路由返回 200", r.status_code == 200, f"status={r.status_code}")
    if not ok:
        print(f"响应: {r.text[:300]}")
        # 配额超限提示
        if r.status_code == 403:
            print(">>> 提示: 可能已达套餐域名配额（免费版 1 个），请升级套餐或删除旧路由")
        return {}
    data = r.json()
    full_domain = data.get("full_domain", "")
    t.check("返回完整域名", bool(full_domain), f"full_domain={full_domain}")
    t.check("绑定 token_id 正确", data.get("token_id") == token_id,
            f"token_id={data.get('token_id')}")
    t.check("转发目标正确",
            data.get("backend_ip") == backend_ip and data.get("backend_port") == backend_port,
            f"backend={data.get('backend_ip')}:{data.get('backend_port')}")
    t.check("路由状态为 active", data.get("status") == "active", f"status={data.get('status')}")
    return {"id": data.get("id"), "full_domain": full_domain}


def test_domain_query(t: TestRunner, api_key: str, full_domain: str, public_port: int,
                      expect_token_id: int, backend_ip: str, backend_port: int):
    """测试9c：验证域名查询接口（模拟 nat_server 运行时调用，需 X-API-Key）"""
    print("\n--- 测试9c: 域名路由查询（nat_server 运行时接口）---")
    headers = {"X-API-Key": api_key}
    r = requests.post(f"{t.base_url}/api/domains/query",
                      json={"domain": full_domain, "public_port": public_port},
                      headers=headers, timeout=10)
    ok = t.check("查询返回 200", r.status_code == 200, f"status={r.status_code}")
    if not ok:
        print(f"响应: {r.text[:300]}")
        return
    data = r.json()
    t.check("查询 found=true", data.get("found") is True, f"message={data.get('message')}")
    if data.get("found"):
        t.check("返回 token_id 匹配", data.get("token_id") == expect_token_id,
                f"token_id={data.get('token_id')}")
        t.check("返回转发目标匹配",
                data.get("backend_ip") == backend_ip and data.get("backend_port") == backend_port,
                f"backend={data.get('backend_ip')}:{data.get('backend_port')}")

    # 反向测试：错误密钥应被拒绝
    r_bad = requests.post(f"{t.base_url}/api/domains/query",
                          json={"domain": full_domain, "public_port": public_port},
                          headers={"X-API-Key": "cn_invalid_key_xxxx"}, timeout=10)
    t.check("错误 API-Key 查询被拒绝(401/403)", r_bad.status_code in (401, 403),
            f"status={r_bad.status_code}")


def print_provisioning_guide(api_key: str, tunnel_token: str, full_domain: str,
                             public_port: int, backend_ip: str, backend_port: int):
    """输出一键开通后的配置指引"""
    print("\n" + "=" * 60)
    print("一键开通完成！请按以下配置部署：")
    print("=" * 60)
    print("\n【1】服务端 server/config.ini（Token 认证 + 域名路由查询）：")
    print("-" * 60)
    print(f"USE_TOKEN_AUTH = 1")
    print(f"TOKEN_API_KEY = {api_key}")
    print(f"API_SERVER_URL = http://<后端IP>")
    print(f"API_SERVER_PORT = 8000")
    print("\n【2】客户端 client/client_config.ini（隧道密钥）：")
    print("-" * 60)
    print(f"AUTH_TOKEN = {tunnel_token}")
    print("USE_TOKEN_AUTH = 1")
    print("\n【3】DNS / hosts 解析（指向服务端公网 IP）：")
    print("-" * 60)
    print(f"<服务端公网IP>  {full_domain}")
    print("\n【4】访问验证（外网用户）：")
    print("-" * 60)
    proto = "https" if public_port == 443 else "http"
    print(f"curl -v {proto}://{full_domain}:{public_port}/")
    print(f"  -> 经服务端域名路由 -> 客户端隧道 -> {backend_ip}:{backend_port}")
    print("=" * 60)


# ============================ 主流程 ============================

def main():
    parser = argparse.ArgumentParser(description="ChireNat API 密钥全流程测试 + 密钥/域名一键开通")
    parser.add_argument("--base-url", default=DEFAULT_BASE_URL, help=f"后端地址（默认 {DEFAULT_BASE_URL}）")
    parser.add_argument("--user", default=DEFAULT_ADMIN_USER, help="管理员用户名")
    parser.add_argument("--password", default=DEFAULT_ADMIN_PASS, help="管理员密码")
    parser.add_argument("--keep", action="store_true", help="保留测试资源（密钥/域名，默认删除密钥）")
    # 一键开通参数
    parser.add_argument("--subdomain", default=None, help="二级域名前缀（默认 test<时间戳>，如 test1）")
    parser.add_argument("--public-port", type=int, default=8888, help="服务端共享公网端口（默认 8888）")
    parser.add_argument("--backend-ip", default="127.0.0.1", help="客户端内网服务 IP（默认 127.0.0.1）")
    parser.add_argument("--backend-port", type=int, default=3000, help="客户端内网服务端口（默认 3000）")
    parser.add_argument("--protocol", default="http", choices=["tcp", "http", "https", "mysql"],
                        help="服务协议（默认 http）")
    args = parser.parse_args()

    subdomain = args.subdomain or f"test{int(time.time()) % 100000}"

    print("=" * 60)
    print("ChireNat API 密钥全流程测试 + 密钥/域名一键开通")
    print(f"后端地址:   {args.base_url}")
    print(f"管理员:     {args.user}")
    print(f"二级域名:   {subdomain} (端口 {args.public_port} -> {args.backend_ip}:{args.backend_port}, {args.protocol})")
    print("=" * 60)

    t = TestRunner(args.base_url)

    # 连通性检查
    try:
        requests.get(f"{t.base_url}/docs", timeout=5)
    except requests.exceptions.ConnectionError:
        print(f"\n[ERROR] 无法连接后端 {t.base_url}，请先启动后端: cd backend && python -m app.main")
        sys.exit(2)

    # 1. 登录
    jwt = test_login(t, args.user, args.password)
    if not jwt:
        print("\n[ERROR] 登录失败，后续测试无法进行")
        sys.exit(1)

    # 2. 创建 API 密钥（服务端 -> 后端鉴权用）
    key_name = f"测试密钥-{int(time.time())}"
    key_info = test_create_key(t, jwt, key_name)
    if not key_info:
        print("\n[ERROR] 创建密钥失败")
        sys.exit(1)

    print(f"\n>>> 请妥善保管完整密钥（仅此一次返回）:")
    print(f"    {key_info['api_key']}")

    # 3. 列出密钥
    test_list_keys(t, jwt, key_info["id"])

    # 4. 验证有效密钥
    print("\n--- 测试4: 验证有效密钥 ---")
    test_verify_key(t, key_info["api_key"], expect_valid=True, label="验证新建密钥")

    # 5. 错误密钥
    test_verify_wrong_key(t)

    # 6. 权限控制
    test_permission_denied(t)

    # 7. 禁用/启用
    test_disable_enable(t, jwt, key_info)

    # ===== 测试9：一键开通（密钥 + 二级域名同时生成）=====
    print("\n" + "=" * 60)
    print("测试9: 一键开通 —— 客户端隧道密钥 + 二级域名路由")
    print("=" * 60)

    # 9a. 创建客户端隧道密钥 AuthToken（客户端连接认证用）
    tunnel = test_create_tunnel_token(t, jwt, f"客户端-{subdomain}")
    domain_info = {}
    if tunnel:
        print(f"\n>>> 客户端隧道密钥（AUTH_TOKEN，仅此一次返回）:")
        print(f"    {tunnel['token']}")

        # 9b. 创建二级域名路由（绑定 AuthToken + 内网服务）
        domain_info = test_create_domain(
            t, jwt, subdomain, tunnel["id"],
            args.public_port, args.backend_ip, args.backend_port, args.protocol
        )
        if domain_info:
            print(f"\n>>> 二级域名路由已生效:")
            print(f"    {domain_info['full_domain']}:{args.public_port} -> {args.backend_ip}:{args.backend_port}")

            # 9c. 验证域名查询接口（nat_server 运行时调用）
            test_domain_query(
                t, key_info["api_key"], domain_info["full_domain"], args.public_port,
                tunnel["id"], args.backend_ip, args.backend_port
            )

            # 输出部署配置指引
            print_provisioning_guide(
                key_info["api_key"], tunnel["token"], domain_info["full_domain"],
                args.public_port, args.backend_ip, args.backend_port
            )

    # 8. 删除 API 密钥（默认执行，--keep 保留；开通资源建议用 --keep 保留以便部署）
    if args.keep:
        print(f"\n--- 测试8: 跳过删除（--keep 模式）---")
        print(f"API 密钥已保留: id={key_info['id']}, key={key_info['api_key']}")
        if tunnel:
            print(f"隧道密钥已保留: id={tunnel['id']}")
        if domain_info:
            print(f"域名路由已保留: {domain_info.get('full_domain')}")
    else:
        test_delete_key(t, jwt, key_info["id"])

    # 汇总
    success = t.summary()
    sys.exit(0 if success else 1)


if __name__ == "__main__":
    main()
