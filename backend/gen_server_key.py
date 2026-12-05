#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ChireNat 服务端 API 密钥生成程序

用途：
  为 nat_server（C++ 服务端）生成调用后端 API 所需的密钥（TOKEN_API_KEY / API_KEY）。
  服务端在 Token 认证模式（USE_TOKEN_AUTH=1）下，调用后端
  /api/tunnels/verify、/api/domains/query 时需携带 X-API-Key 请求头，
  本脚本生成的密钥即用于此场景。

前提：
  1. 后端已启动（默认 http://127.0.0.1:8000）
  2. 存在管理员账号（默认 admin/admin123，可用参数覆盖）

使用方法：
  # 最简用法
  python backend/gen_server_key.py

  # 指定后端地址与管理员
  python backend/gen_server_key.py --base-url http://49.233.35.209:8000 --user admin --password admin123

  # 自定义名称 / 限速 / IP 白名单 / 有效期
  python backend/gen_server_key.py --name "生产-服务端A" --rate-limit 600 \
      --allowed-ips "10.0.0.1,192.168.1.0/24" --expires-days 365

输出：
  - 完整密钥（仅此一次显示，请立即复制保存）
  - 可直接粘贴到 server/config.ini 的配置片段

依赖：
  pip install requests
"""

import argparse
import sys
import time

try:
    import requests
except ImportError:
    print("[ERROR] 缺少 requests 库，请执行: pip install requests")
    sys.exit(1)

DEFAULT_BASE_URL = "http://127.0.0.1:8000"
DEFAULT_ADMIN_USER = "admin"
DEFAULT_ADMIN_PASS = "admin123"


def die(msg: str, code: int = 1):
    print(f"\n[ERROR] {msg}")
    sys.exit(code)


def login(base_url: str, user: str, password: str) -> str:
    """管理员登录，返回 JWT"""
    r = requests.post(f"{base_url}/api/auth/login",
                      json={"username": user, "password": password}, timeout=10)
    if r.status_code != 200:
        die(f"登录失败 (HTTP {r.status_code})：{r.text[:200]}\n"
            f"请检查管理员账号密码，或先初始化数据库: mysql -u root -p < backend/scripts/init_mysql.sql")
    data = r.json()
    token = data.get("access_token", "")
    if not token:
        die("登录响应中没有 access_token")
    role = (data.get("user") or {}).get("role", "")
    if role != "admin":
        die(f"账号 {user} 角色为 '{role}'，创建 API 密钥需要 admin 角色")
    return token


def create_key(base_url: str, jwt: str, args) -> dict:
    """创建服务端 API 密钥"""
    payload = {
        "name": args.name,
        "description": args.description or f"nat_server 服务端密钥（由 gen_server_key.py 生成于 {time.strftime('%Y-%m-%d %H:%M:%S')}）",
    }
    if args.rate_limit > 0:
        payload["rate_limit"] = args.rate_limit
    if args.allowed_ips:
        # 后端 allowed_ips 字段为 JSON 字符串（json.loads 解析），需传 json.dumps 结果
        import json
        ip_list = [ip.strip() for ip in args.allowed_ips.split(",") if ip.strip()]
        payload["allowed_ips"] = json.dumps(ip_list)
    if args.expires_days > 0:
        payload["expires_at"] = time.strftime(
            "%Y-%m-%dT%H:%M:%S", time.localtime(time.time() + args.expires_days * 86400))

    r = requests.post(f"{base_url}/api/keys", json=payload,
                      headers={"Authorization": f"Bearer {jwt}"}, timeout=10)
    if r.status_code != 200:
        die(f"创建密钥失败 (HTTP {r.status_code})：{r.text[:300]}")
    return r.json()


def main():
    parser = argparse.ArgumentParser(description="生成 nat_server 服务端 API 密钥")
    parser.add_argument("--base-url", default=DEFAULT_BASE_URL, help=f"后端地址（默认 {DEFAULT_BASE_URL}）")
    parser.add_argument("--user", default=DEFAULT_ADMIN_USER, help="管理员用户名")
    parser.add_argument("--password", default=DEFAULT_ADMIN_PASS, help="管理员密码")
    parser.add_argument("--name", default=None, help="密钥名称（默认自动带时间戳）")
    parser.add_argument("--description", default=None, help="密钥描述")
    parser.add_argument("--rate-limit", type=int, default=0, help="每分钟最大请求数，0=不限（默认 0）")
    parser.add_argument("--allowed-ips", default=None, help="IP 白名单，逗号分隔，支持 CIDR（如 10.0.0.1,192.168.1.0/24）")
    parser.add_argument("--expires-days", type=int, default=0, help="有效期天数，0=永不过期（默认 0）")
    args = parser.parse_args()

    base_url = args.base_url.rstrip("/")
    # 回写兜底值到 args，确保 create_key() 读到的是有效字符串而非 None
    if not args.name:
        args.name = f"nat_server-{time.strftime('%Y%m%d-%H%M%S')}"
    key_name = args.name

    print("=" * 60)
    print("ChireNat 服务端 API 密钥生成")
    print(f"后端地址: {base_url}")
    print(f"密钥名称: {key_name}")
    print("=" * 60)

    # 连通性检查
    try:
        requests.get(f"{base_url}/docs", timeout=5)
    except requests.exceptions.ConnectionError:
        die(f"无法连接后端 {base_url}，请先启动后端: cd backend && python -m app.main", code=2)

    # 登录 + 创建
    jwt = login(base_url, args.user, args.password)
    print(f"登录成功，JWT: {jwt}")
    key = create_key(base_url, jwt, args)

    api_key = key.get("api_key", "")
    key_id = key.get("id", 0)
    prefix = key.get("key_prefix", "")
    expires = key.get("expires_at") or "永不过期"

    if not api_key:
        die("后端未返回完整密钥（api_key 字段为空），创建结果异常")

    # 输出结果
    print("\n" + "=" * 60)
    print("密钥创建成功！（完整密钥仅此一次显示，请立即复制）")
    print("=" * 60)
    print(f"\n密钥 ID:     {key_id}")
    print(f"密钥前缀:   {prefix}")
    print(f"有效期至:   {expires}")
    print(f"完整密钥:\n\n    {api_key}\n")

    print("-" * 60)
    print("配置方法：编辑 server/config.ini（Token 认证模式）")
    print("-" * 60)
    # 解析后端地址为 host + port（API_SERVER_URL 只填 host，端口单独填）
    from urllib.parse import urlparse
    p = urlparse(base_url)
    api_host = p.hostname or "127.0.0.1"
    api_port = p.port or (443 if p.scheme == "https" else 8000)
    print(f"""
USE_TOKEN_AUTH = 1
API_KEY = {api_key}
API_SERVER_URL = {api_host}
API_SERVER_PORT = {api_port}
""")
    print("-" * 60)
    print("安全提示：")
    print("  1. 完整密钥只显示这一次，数据库仅存 bcrypt 哈希，丢失只能重新生成")
    print("  2. 密钥泄露时处理：先创建新密钥部署到服务端，再禁用/删除旧密钥（零停机轮换）")
    print("  3. 可通过 GET /api/keys 查看使用情况（last_used_at / request_count）")
    print("=" * 60)


if __name__ == "__main__":
    main()
