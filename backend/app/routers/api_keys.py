import json
import ipaddress
from fastapi import APIRouter, Depends, HTTPException, Header, status, Request
from sqlalchemy.orm import Session
from datetime import datetime, timezone, timedelta
from typing import Optional

from ..database import get_db
from ..models.user import User, UserStatus, UserRole
from ..models.api_key import ApiKey, ApiKeyStatus
from ..schemas.api_key import (
    ApiKeyCreate,
    ApiKeyResponse,
    ApiKeyCreateResponse,
    ApiKeyVerifyRequest,
    ApiKeyVerifyResponse,
)
from ..utils.security import generate_api_key, hash_password, verify_password
from ..utils.timeutil import is_expired
from ..config import settings

router = APIRouter(prefix="/api/keys", tags=["API Keys"])


# ============================ 管理员鉴权 ============================

async def get_admin_user(authorization: Optional[str] = Header(None), db: Session = Depends(get_db)) -> User:
    """管理员鉴权：复用 JWT 体系，额外校验 admin 角色"""
    from ..utils.security import verify_token

    if not authorization or not authorization.startswith("Bearer "):
        raise HTTPException(status_code=status.HTTP_401_UNAUTHORIZED, detail="无效的授权令牌")

    token = authorization.split(" ")[1]
    payload = verify_token(token)
    if not payload:
        raise HTTPException(status_code=status.HTTP_401_UNAUTHORIZED, detail="令牌无效或已过期")

    user = db.query(User).filter(User.id == payload["user_id"]).first()
    if not user:
        raise HTTPException(status_code=status.HTTP_401_UNAUTHORIZED, detail="用户不存在")
    if user.status != UserStatus.ACTIVE:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="账号已被禁用")
    if user.role != UserRole.ADMIN:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="仅管理员可操作")

    return user


def _check_ip_allowed(allowed_ips_json: Optional[str], client_ip: Optional[str]) -> bool:
    """校验客户端 IP 是否在允许列表中"""
    if not allowed_ips_json:
        return True
    if not client_ip:
        return False
    try:
        allowed_list = json.loads(allowed_ips_json)
        for entry in allowed_list:
            if "/" in entry:
                network = ipaddress.ip_network(entry, strict=False)
                if ipaddress.ip_address(client_ip) in network:
                    return True
            elif entry == client_ip:
                return True
        return False
    except (json.JSONDecodeError, ValueError):
        return True  # 配置异常时放行（避免误杀）


# ============================ 管理员 CRUD ============================

@router.post("", response_model=ApiKeyCreateResponse)
async def create_api_key(
    key_data: ApiKeyCreate,
    admin: User = Depends(get_admin_user),
    db: Session = Depends(get_db)
):
    """创建 API 密钥（仅管理员）。完整密钥仅此一次返回，后续不可查看。"""
    full_key, prefix = generate_api_key()
    key_hash = hash_password(full_key)

    new_key = ApiKey(
        name=key_data.name,
        key_prefix=prefix,
        key_hash=key_hash,
        description=key_data.description,
        rate_limit=key_data.rate_limit or settings.API_KEY_DEFAULT_RATE_LIMIT,
        allowed_ips=key_data.allowed_ips,
        expires_at=key_data.expires_at,
        created_by=admin.id,
    )
    db.add(new_key)
    db.commit()
    db.refresh(new_key)

    return ApiKeyCreateResponse(
        id=new_key.id,
        name=new_key.name,
        key_prefix=new_key.key_prefix,
        status=new_key.status.value,
        description=new_key.description,
        rate_limit=new_key.rate_limit,
        allowed_ips=new_key.allowed_ips,
        expires_at=new_key.expires_at,
        last_used_at=new_key.last_used_at,
        last_used_ip=new_key.last_used_ip,
        request_count=new_key.request_count,
        created_at=new_key.created_at,
        api_key=full_key,
    )


@router.get("", response_model=list[ApiKeyResponse])
async def list_api_keys(
    admin: User = Depends(get_admin_user),
    db: Session = Depends(get_db)
):
    """列出所有 API 密钥（仅管理员，不返回完整密钥）"""
    keys = db.query(ApiKey).order_by(ApiKey.created_at.desc()).all()
    return [
        ApiKeyResponse(
            id=k.id,
            name=k.name,
            key_prefix=k.key_prefix,
            status=k.status.value,
            description=k.description,
            rate_limit=k.rate_limit,
            allowed_ips=k.allowed_ips,
            expires_at=k.expires_at,
            last_used_at=k.last_used_at,
            last_used_ip=k.last_used_ip,
            request_count=k.request_count,
            created_at=k.created_at,
        )
        for k in keys
    ]


@router.patch("/{key_id}/status")
async def update_api_key_status(
    key_id: int,
    new_status: str,
    admin: User = Depends(get_admin_user),
    db: Session = Depends(get_db)
):
    """启用/禁用密钥（仅管理员）。用于密钥轮换：先启用新密钥，再禁用旧密钥。"""
    key = db.query(ApiKey).filter(ApiKey.id == key_id).first()
    if not key:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="密钥不存在")

    try:
        key.status = ApiKeyStatus(new_status)
    except ValueError:
        raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail=f"无效状态: {new_status}")

    db.commit()
    return {"message": f"密钥状态已更新为 {new_status}", "key_id": key_id}


@router.delete("/{key_id}")
async def delete_api_key(
    key_id: int,
    admin: User = Depends(get_admin_user),
    db: Session = Depends(get_db)
):
    """删除 API 密钥（仅管理员）。建议用禁用代替删除以保留审计记录。"""
    key = db.query(ApiKey).filter(ApiKey.id == key_id).first()
    if not key:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="密钥不存在")

    db.delete(key)
    db.commit()
    return {"message": "密钥已删除", "key_id": key_id}


# ============================ 服务端验证接口 ============================

@router.post("/verify", response_model=ApiKeyVerifyResponse)
async def verify_api_key(
    request: Request,
    verify_data: ApiKeyVerifyRequest,
    db: Session = Depends(get_db)
):
    """验证 API Key（nat_server 调用，无需 JWT 鉴权）

    验证流程：
    1. 遍历所有 ACTIVE 密钥，用 bcrypt 校验匹配
    2. 校验过期时间
    3. 校验 IP 白名单
    4. 更新 last_used_at / last_used_ip / request_count
    """
    client_ip = verify_data.client_ip or request.client.host

    active_keys = db.query(ApiKey).filter(ApiKey.status == ApiKeyStatus.ACTIVE).all()

    for key in active_keys:
        if verify_password(verify_data.api_key, key.key_hash):
            # 匹配成功，执行附加校验
            if is_expired(key.expires_at):
                return ApiKeyVerifyResponse(valid=False, message="密钥已过期")

            if not _check_ip_allowed(key.allowed_ips, client_ip):
                return ApiKeyVerifyResponse(
                    valid=False, message=f"IP {client_ip} 不在允许列表"
                )

            # 更新使用记录
            key.last_used_at = datetime.now(timezone.utc)
            key.last_used_ip = client_ip
            key.request_count = (key.request_count or 0) + 1
            db.commit()

            return ApiKeyVerifyResponse(
                valid=True,
                rate_limit=key.rate_limit,
                message="验证成功",
            )

    # 数据库无匹配密钥，回退到配置文件中的静态密钥（兼容旧部署）
    if settings.TUNNEL_API_KEY and verify_data.api_key == settings.TUNNEL_API_KEY:
        return ApiKeyVerifyResponse(
            valid=True,
            rate_limit=0,
            message="验证成功（静态密钥回退）",
        )

    return ApiKeyVerifyResponse(valid=False, message="无效的 API 密钥")
