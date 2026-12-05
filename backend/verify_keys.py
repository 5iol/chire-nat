#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ChireNat 密钥可用性测试程序

验证两类密钥是否可用：
  1. 服务端 API Key（server/config.ini 的 API_KEY）
     → 调用 POST /api/keys/verify
     → nat_server 用它向后端证明身份（调 verify/domains/query 接口）
  2. 客户端隧道 Token（client/client_config.ini 的 AUTH_TOKEN）
     → 调用 POST /api/tunnels/verify（需携带有效 API Key）
     → nat_client 用它连接 nat_server 完成认证

支持两种输入方式：
  - 自动读取 config.ini（服务端/客户端），无需手抄密钥
  - 命令行 --api-key / --auth-token 直接传入

使用示例：
  # 1) 自动读取 server/ 和 client/ 下的 config.ini，测试两类密钥
  python backend/verify_keys.py

  # 2) 指定后端地址
  python backend/verify_keys.py --base-url http://49.233.35.209:8000

  # 3) 手动传入密钥
  python backend/verify_keys.py --api-key cn_xxxx --auth-token 8a3f...

  # 4) 只测某一类
  python backend/verify_keys.py --only api
  python backend/verify_keys.py --only token

依赖：pip install requests
"""

import argparse
import configparser
import os
import sys

try:
    import requests
except ImportError:
    print("[ERROR] 缺少 requests 库，请执行: pip install requests")
    sys.exit(1)

DEFAULT_BASE_URL = "http://127.0.0.1:8000"

# config.ini 路径（相对项目根；脚本在 backend/ 下，项目根是上一级）
PROJECT_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SERVER_CONFIG = os.path.join(PROJECT_ROOT, "server", "config.ini")
CLIENT_CONFIG = os.path.join(PROJECT_ROOT, "client", "client_config.ini")


def load_ini_value(path: str, key: str) -> str:
    """从简单 key=value 格式的 ini 文件读取值（兼容 # ; 行内注释，无 section 结构）"""
    if not os.path.exists(path):
        return ""
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or line.startswith(";") or line.startswith("["):
                continue
            if "=" not in line:
                continue
            k, _, v = line.partition("=")
            if k.strip().upper() == key.upper():
                # 去掉行内注释和空白引号
                v = v.split("#")[0].split(";")[0].strip().strip('"').strip("'")
                return v
    return ""


def report_ok(msg: str):
    print(f"  [可用] {msg}")


def report_bad(msg: str):
    print(f"  [失效] {msg}")


def report_info(msg: str):
    print(f"        {msg}")


# ============================ API Key（服务端密钥）============================

def test_api_key(base_url: str, api_key: str) -> bool:
    """验证服务端 API Key：POST /api/keys/verify"""
    print("\n[1] 服务端 API Key 测试（POST /api/keys/verify）")
    if not api_key:
        report_bad("未提供 API Key（server/config.ini 的 API_KEY 为空，或用 --api-key 传入）")
        print("        → Token 认证模式（USE_TOKEN_AUTH=1）下服务端必须配置此项")
        return False

    print(f"        密钥前缀: {api_key[:8]}...")
    try:
        r = requests.post(f"{base_url}/api/keys/verify",
                          json={"api_key": api_key, "client_ip": "0.0.0.0"}, timeout=10)
    except requests.exceptions.RequestException as e:
        report_bad(f"请求异常：{e}")
        return False

    if r.status_code == 401 or r.status_code == 403:
        report_bad(f"鉴权失败 (HTTP {r.status_code})：{r.text[:200]}")
        return False
    if r.status_code != 200:
        report_bad(f"异常响应 (HTTP {r.status_code})：{r.text[:200]}")
        return False

    data = r.json()
    if data.get("valid"):
        report_ok(f"API Key 有效 —— {data.get('message', '')}")
        rl = data.get("rate_limit", 0)
        report_info(f"限速: {rl if rl else '不限速'} 次/分钟")
        return True
    else:
        report_bad(f"API Key 无效 —— {data.get('message', '未知原因')}")
        print("        → 可能原因：密钥错误 / 已禁用 / 已过期")
        return False


# ============================ AuthToken（客户端隧道密钥）============================

def test_auth_token(base_url: str, api_key: str, auth_token: str) -> bool:
    """验证客户端隧道 Token：POST /api/tunnels/verify（需 X-API-Key）"""
    print("\n[2] 客户端隧道 Token 测试（POST /api/tunnels/verify）")
    if not auth_token:
        report_bad("未提供隧道 Token（client/client_config.ini 的 AUTH_TOKEN 为空，或用 --auth-token 传入）")
        return False

    print(f"        Token 前缀: {auth_token[:10]}...")

    # 前置校验：识别"密钥混用"——API Key（cn_ 前缀）误填到客户端 AUTH_TOKEN
    if auth_token.startswith("cn_") or auth_token.startswith("ck_"):
        report_bad("疑似密钥填错：AUTH_TOKEN 填的是服务端 API Key（cn_/ck_ 前缀）")
        print("        → API Key 是【服务端】用的（server/config.ini 的 API_KEY，对应 X-API-Key 头）")
        print("        → 客户端 AUTH_TOKEN 必须填【隧道密钥】，由 POST /api/tunnels/auth-token 生成")
        print("        → 一键生成隧道密钥+域名: python backend/test_api_key.py --keep")
        return False

    if not api_key:
        report_bad("缺少 API Key，无法测试 Token（/tunnels/verify 需要 X-API-Key 头）")
        return False

    try:
        r = requests.post(f"{base_url}/api/tunnels/verify",
                          json={"token": auth_token},
                          headers={"X-API-Key": api_key}, timeout=10)
    except requests.exceptions.RequestException as e:
        report_bad(f"请求异常：{e}")
        return False

    if r.status_code in (401, 403):
        report_bad(f"鉴权失败 (HTTP {r.status_code})：{r.text[:200]}")
        print("        → 请先确认 API Key 有效（见上方测试[1]）")
        return False
    if r.status_code != 200:
        report_bad(f"异常响应 (HTTP {r.status_code})：{r.text[:200]}")
        return False

    data = r.json()
    if not data.get("valid"):
        report_bad(f"Token 无效 —— {data.get('message', '未知原因')}")
        print("        → 可能原因：Token 不存在 / 已撤销 / 已过期 / 所属用户被停用")
        return False

    report_ok(f"Token 有效 —— 用户: {data.get('username', '?')} (user_id={data.get('user_id', '?')})")

    # 套餐配额
    quota = data.get("quota") or {}
    if quota:
        report_info("套餐配额:")
        report_info(f"  套餐: {quota.get('plan_name', '?')}（等级 {quota.get('plan_level', '?')}）")
        report_info(f"  最大并发连接: {quota.get('max_connections', '?')}")
        report_info(f"  最大隧道数:   {quota.get('max_tunnels', '?')}")
        bw = quota.get('bandwidth_limit_kbps', 0)
        report_info(f"  带宽限制:     {str(bw) + ' kbps' if bw else '不限'}")
        dt = quota.get('daily_traffic_limit_mb', 0)
        report_info(f"  日流量上限:   {str(dt) + ' MB' if dt else '不限'}")

    # 端口映射
    mappings = data.get("mappings") or []
    report_info(f"端口映射: {len(mappings)} 条")
    for m in mappings[:10]:
        report_info(f"  - {m.get('name', '?')}: {m.get('tunnel_port')} -> "
                    f"{m.get('local_host')}:{m.get('local_port')} ({m.get('protocol')})")

    # 域名路由
    routes = data.get("domain_routes") or []
    report_info(f"二级域名路由: {len(routes)} 条")
    for dr in routes[:10]:
        report_info(f"  - {dr.get('full_domain')}:{dr.get('public_port')} -> "
                    f"{dr.get('backend_ip')}:{dr.get('backend_port')} ({dr.get('protocol')})")

    return True


def main():
    parser = argparse.ArgumentParser(description="ChireNat 密钥可用性测试")
    parser.add_argument("--base-url", default=None, help=f"后端地址（默认从配置读取或 {DEFAULT_BASE_URL}）")
    parser.add_argument("--api-key", default=None, help="服务端 API Key（不传则自动读 server/config.ini）")
    parser.add_argument("--auth-token", default=None, help="客户端隧道 Token（不传则自动读 client/client_config.ini）")
    parser.add_argument("--only", choices=["api", "token"], default=None, help="只测某一类密钥")
    args = parser.parse_args()

    # 自动从 config.ini 读取
    api_key = args.api_key or load_ini_value(SERVER_CONFIG, "API_KEY")
    auth_token = args.auth_token or load_ini_value(CLIENT_CONFIG, "AUTH_TOKEN")

    # 后端地址：命令行 > 服务端配置 > 默认
    base_url = args.base_url
    if not base_url:
        host = load_ini_value(SERVER_CONFIG, "API_SERVER_URL")
        port = load_ini_value(SERVER_CONFIG, "API_SERVER_PORT") or "8000"
        if host:
            base_url = f"http://{host}:{port}"
        else:
            base_url = DEFAULT_BASE_URL

    print("=" * 60)
    print("ChireNat 密钥可用性测试")
    print(f"后端地址: {base_url}")
    print("=" * 60)

    # 连通性检查
    try:
        requests.get(f"{base_url}/docs", timeout=5)
    except requests.exceptions.RequestException:
        print(f"\n[ERROR] 无法连接后端 {base_url}，请确认后端已启动（cd backend && python -m app.main）")
        sys.exit(2)

    api_ok, token_ok = None, None
    if args.only != "token":
        api_ok = test_api_key(base_url, api_key)
    if args.only != "api":
        token_ok = test_auth_token(base_url, api_key, auth_token)

    # 汇总
    print("\n" + "=" * 60)
    print("测试结论")
    print("=" * 60)
    if args.only != "token":
        print(f"  服务端 API Key : {'✓ 可用' if api_ok else '✗ 不可用/未配置'}")
    if args.only != "api":
        print(f"  客户端 AuthToken: {'✓ 可用' if token_ok else '✗ 不可用/未配置'}")
    print("=" * 60)

    # 部署建议
    if api_ok is False:
        print("\n提示: 服务端 API Key 不可用 → 生成新密钥: python backend/gen_server_key.py")
    if token_ok is False:
        print("提示: 客户端 Token 不可用 → 一键开通隧道密钥+域名: "
              "python backend/test_api_key.py --keep")

    failed = (api_ok is False) or (token_ok is False)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
