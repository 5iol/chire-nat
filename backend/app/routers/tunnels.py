from fastapi import APIRouter, Depends, HTTPException, status, Header, Request
from sqlalchemy.orm import Session
from datetime import datetime, timedelta, timezone
from typing import Optional

from ..database import get_db
from ..models.user import User, UserStatus, UserRole
from ..models.token import AuthToken, TokenStatus
from ..models.mapping import PortMapping
from ..models.api_key import ApiKey, ApiKeyStatus
from ..models.domain_route import DomainRoute, DomainRouteStatus
from ..models.membership import MembershipPlan, UserSubscription, SubscriptionStatus
from ..schemas.auth import TunnelTokenCreate, TunnelTokenResponse, TokenVerifyRequest, TokenVerifyResponse
from ..utils.security import generate_tunnel_token, verify_token, verify_password
from ..utils.timeutil import is_expired
from ..config import settings

router = APIRouter(prefix="/api/tunnels", tags=["Tunnel Tokens"])

async def get_current_user(authorization: Optional[str] = Header(None), db: Session = Depends(get_db)) -> User:
    if not authorization or not authorization.startswith("Bearer "):
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="无效的授权令牌"
        )
    
    token = authorization.split(" ")[1]
    payload = verify_token(token)
    
    if not payload:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="令牌无效或已过期"
        )
    
    user = db.query(User).filter(User.id == payload["user_id"]).first()
    if not user:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="用户不存在"
        )
    
    if user.status != UserStatus.ACTIVE:
        raise HTTPException(
            status_code=status.HTTP_403_FORBIDDEN,
            detail="账号已被禁用"
        )
    
    return user

@router.post("/auth-token", response_model=TunnelTokenResponse)
async def create_tunnel_token(
    token_data: TunnelTokenCreate,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    token_value = generate_tunnel_token()
    expires_at = datetime.now(timezone.utc) + timedelta(days=30)
    
    new_token = AuthToken(
        user_id=current_user.id,
        token=token_value,
        description=token_data.description or "客户端 Token",
        expires_at=expires_at
    )
    db.add(new_token)
    db.commit()
    db.refresh(new_token)
    
    return TunnelTokenResponse(
        id=new_token.id,
        token=new_token.token,
        description=new_token.description,
        status=new_token.status.value,
        expires_at=new_token.expires_at,
        last_used_at=new_token.last_used_at,
        created_at=new_token.created_at
    )

@router.get("/auth-token", response_model=list[TunnelTokenResponse])
async def list_tunnel_tokens(
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    tokens = db.query(AuthToken).filter(AuthToken.user_id == current_user.id).all()
    
    return [
        TunnelTokenResponse(
            id=token.id,
            token=token.token,
            description=token.description,
            status=token.status.value,
            expires_at=token.expires_at,
            last_used_at=token.last_used_at,
            created_at=token.created_at
        )
        for token in tokens
    ]

@router.delete("/auth-token/{token_id}")
async def revoke_tunnel_token(
    token_id: int,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    token = db.query(AuthToken).filter(
        AuthToken.id == token_id,
        AuthToken.user_id == current_user.id
    ).first()
    
    if not token:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="Token 不存在"
        )
    
    token.status = TokenStatus.REVOKED
    db.commit()
    
    return {"message": "Token 已撤销"}

@router.post("/verify", response_model=TokenVerifyResponse)
async def verify_tunnel_token(
    request: Request,
    verify_data: TokenVerifyRequest,
    x_api_key: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """验证 tunnel token（nat_server 调用）

    API Key 校验流程：
    1. 遍历数据库中所有 ACTIVE 密钥，用 bcrypt 匹配
    2. 无匹配时回退到配置文件静态密钥（兼容旧部署）
    """
    if not x_api_key:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="缺少 X-API-Key 请求头"
        )

    # 数据库密钥校验
    api_key_valid = False
    active_keys = db.query(ApiKey).filter(ApiKey.status == ApiKeyStatus.ACTIVE).all()
    client_ip = request.client.host if request.client else None

    for key in active_keys:
        if is_expired(key.expires_at):
            continue
        if verify_password(x_api_key, key.key_hash):
            api_key_valid = True
            key.last_used_at = datetime.now(timezone.utc)
            key.last_used_ip = client_ip
            key.request_count = (key.request_count or 0) + 1
            db.commit()
            break

    # 回退到静态密钥
    if not api_key_valid and settings.TUNNEL_API_KEY and x_api_key == settings.TUNNEL_API_KEY:
        api_key_valid = True

    if not api_key_valid:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="无效的 API 密钥"
        )
    
    token = db.query(AuthToken).filter(AuthToken.token == verify_data.token).first()
    
    if not token:
        return TokenVerifyResponse(
            valid=False,
            message="Token 不存在"
        )
    
    if token.status != TokenStatus.ACTIVE:
        return TokenVerifyResponse(
            valid=False,
            message="Token 已被撤销"
        )
    
    if is_expired(token.expires_at):
        return TokenVerifyResponse(
            valid=False,
            message="Token 已过期"
        )
    
    user = db.query(User).filter(User.id == token.user_id).first()
    if not user or user.status != UserStatus.ACTIVE:
        return TokenVerifyResponse(
            valid=False,
            message="用户无效"
        )
    
    mappings = db.query(PortMapping).filter(
        PortMapping.user_id == user.id,
        PortMapping.status == "active"
    ).all()

    mapping_list = [
        {
            "id": m.id,
            "name": m.name,
            "tunnel_port": m.tunnel_port,
            "local_host": m.local_host,
            "local_port": m.local_port,
            "protocol": m.protocol.value
        }
        for m in mappings
    ]

    # 返回该密钥绑定的域名路由（nat_server 用于 SNI/Host 域名路由分发）
    domain_routes = db.query(DomainRoute).filter(
        DomainRoute.token_id == token.id,
        DomainRoute.status == DomainRouteStatus.ACTIVE,
    ).all()

    domain_route_list = [
        {
            "id": dr.id,
            "full_domain": dr.full_domain,
            "subdomain": dr.subdomain,
            "public_port": dr.public_port,
            "backend_ip": dr.backend_ip,
            "backend_port": dr.backend_port,
            "protocol": dr.service_protocol,
            "bandwidth_limit_kbps": dr.bandwidth_limit_kbps,
            "max_connections": dr.max_connections,
        }
        for dr in domain_routes
    ]

    token.last_used_at = datetime.now(timezone.utc)
    db.commit()

    # 获取用户套餐配额（供 nat_server 限流使用）
    sub = db.query(UserSubscription).filter(
        UserSubscription.user_id == user.id,
        UserSubscription.status == SubscriptionStatus.ACTIVE,
    ).order_by(UserSubscription.created_at.desc()).first()

    if sub and sub.is_active:
        plan = sub.plan
    else:
        plan = db.query(MembershipPlan).filter(
            MembershipPlan.level == 0,
            MembershipPlan.status == "active",
        ).first()

    quota = {
        "plan_name": plan.name if plan else "免费版",
        "plan_level": plan.level if plan else 0,
        "max_domains": plan.max_domains if plan else 1,
        "max_connections": plan.max_connections if plan else 10,
        "max_tunnels": plan.max_tunnels if plan else 1,
        "bandwidth_limit_kbps": plan.bandwidth_limit_kbps if plan else 1024,
        "daily_traffic_limit_mb": plan.daily_traffic_limit_mb if plan else 0,
    }

    return TokenVerifyResponse(
        valid=True,
        user_id=user.id,
        username=user.username,
        mappings=mapping_list,
        domain_routes=domain_route_list,
        quota=quota,
        message="验证成功"
    )