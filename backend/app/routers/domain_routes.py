import re
from fastapi import APIRouter, Depends, HTTPException, status, Header, Request
from sqlalchemy.orm import Session
from datetime import datetime, timezone
from typing import Optional, List

from ..database import get_db
from ..models.user import User, UserStatus, UserRole
from ..models.token import AuthToken, TokenStatus
from ..models.api_key import ApiKey, ApiKeyStatus
from ..models.domain_route import DomainRoute, DomainRouteStatus
from ..models.membership import MembershipPlan, UserSubscription, SubscriptionStatus
from ..schemas.domain_route import (
    DomainRouteCreate,
    DomainRouteUpdate,
    DomainRouteResponse,
    DomainRouteQuery,
    DomainRouteQueryResponse,
    DomainBatchImportItem,
    DomainBatchImportResponse,
)
from ..utils.security import verify_password
from ..utils.timeutil import is_expired
from ..config import settings


def _get_user_quota(db: Session, user_id: int):
    """获取用户当前套餐配额"""
    sub = db.query(UserSubscription).filter(
        UserSubscription.user_id == user_id,
        UserSubscription.status == SubscriptionStatus.ACTIVE,
    ).order_by(UserSubscription.created_at.desc()).first()

    if not sub or not sub.is_active:
        plan = db.query(MembershipPlan).filter(
            MembershipPlan.level == 0,
            MembershipPlan.status == "active",
        ).first()
    else:
        plan = sub.plan

    if not plan:
        return {"max_domains": 1, "max_connections": 10, "max_tunnels": 1,
                "bandwidth_limit_kbps": 1024, "enable_domain_routing": True, "enable_https": True}
    return {
        "max_domains": plan.max_domains,
        "max_connections": plan.max_connections,
        "max_tunnels": plan.max_tunnels,
        "bandwidth_limit_kbps": plan.bandwidth_limit_kbps,
        "enable_domain_routing": plan.enable_domain_routing,
        "enable_https": plan.enable_https,
    }

router = APIRouter(prefix="/api/domains", tags=["Domain Routes"])


# ============================ 辅助函数 ============================

def _subdomain_valid(sub: str) -> bool:
    """子域名格式校验：字母数字-._"""
    return bool(re.match(r"^[a-zA-Z0-9][a-zA-Z0-9._-]{0,98}[a-zA-Z0-9]$", sub))


def _build_full_domain(subdomain: str) -> str:
    """拼接完整域名"""
    base = settings.BASE_DOMAIN
    if subdomain.endswith(base):
        return subdomain
    return f"{subdomain}.{base}"


def _require_auth(authorization: Optional[str], db: Session) -> User:
    """JWT 鉴权"""
    from ..utils.security import verify_token

    if not authorization or not authorization.startswith("Bearer "):
        raise HTTPException(status_code=status.HTTP_401_UNAUTHORIZED, detail="无效的授权令牌")
    token = authorization.split(" ")[1]
    payload = verify_token(token)
    if not payload:
        raise HTTPException(status_code=status.HTTP_401_UNAUTHORIZED, detail="令牌无效或已过期")
    user = db.query(User).filter(User.id == payload["user_id"]).first()
    if not user or user.status != UserStatus.ACTIVE:
        raise HTTPException(status_code=status.HTTP_401_UNAUTHORIZED, detail="用户无效")
    return user


def _validate_token_owner(db: Session, token_id: int, user: User) -> AuthToken:
    """检查 token 属于当前用户或当前是管理员"""
    tk = db.query(AuthToken).filter(AuthToken.id == token_id).first()
    if not tk:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="密钥不存在")
    if tk.status != TokenStatus.ACTIVE:
        raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="密钥已被撤销")
    if user.role != UserRole.ADMIN and tk.user_id != user.id:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="无权使用该密钥")
    return tk


# ============================ 用户 CRUD ============================

@router.post("", response_model=DomainRouteResponse)
async def create_domain_route(
    data: DomainRouteCreate,
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """创建域名路由（二级域名 -> 密钥 -> 内网IP:端口）"""
    user = _require_auth(authorization, db)
    _validate_token_owner(db, data.token_id, user)

    if not _subdomain_valid(data.subdomain):
        raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="子域名格式无效")

    full_domain = _build_full_domain(data.subdomain)

    # 域名唯一性
    if db.query(DomainRoute).filter(
        (DomainRoute.subdomain == data.subdomain) | (DomainRoute.full_domain == full_domain)
    ).first():
        raise HTTPException(status_code=status.HTTP_409_CONFLICT, detail=f"域名 {full_domain} 已被占用")

    # 套餐配额校验
    quota = _get_user_quota(db, user.id)
    current_domain_count = db.query(DomainRoute).filter(
        DomainRoute.user_id == user.id,
        DomainRoute.status == DomainRouteStatus.ACTIVE,
    ).count()
    if current_domain_count >= quota["max_domains"]:
        raise HTTPException(
            status_code=status.HTTP_403_FORBIDDEN,
            detail=f"已达套餐域名上限（{quota['max_domains']}个），请升级套餐"
        )
    if not quota["enable_domain_routing"]:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="当前套餐不支持域名路由")
    # HTTPS 校验
    if data.service_protocol in ("https",) and not quota["enable_https"]:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="当前套餐不支持 HTTPS 路由")

    route = DomainRoute(
        user_id=user.id,
        token_id=data.token_id,
        subdomain=data.subdomain,
        full_domain=full_domain,
        service_protocol=data.service_protocol,
        public_port=data.public_port,
        backend_ip=data.backend_ip,
        backend_port=data.backend_port,
        description=data.description,
        bandwidth_limit_kbps=data.bandwidth_limit_kbps,
        max_connections=data.max_connections,
        expires_at=data.expires_at,
    )
    db.add(route)
    db.commit()
    db.refresh(route)

    return DomainRouteResponse(
        id=route.id, subdomain=route.subdomain, full_domain=route.full_domain,
        token_id=route.token_id, service_protocol=route.service_protocol,
        public_port=route.public_port, backend_ip=route.backend_ip, backend_port=route.backend_port,
        description=route.description, bandwidth_limit_kbps=route.bandwidth_limit_kbps,
        max_connections=route.max_connections, current_connections=route.current_connections,
        total_bytes_in=route.total_bytes_in, total_bytes_out=route.total_bytes_out,
        status=route.status.value, expires_at=route.expires_at, last_used_at=route.last_used_at,
        created_at=route.created_at,
    )


@router.get("", response_model=List[DomainRouteResponse])
async def list_domain_routes(
    authorization: Optional[str] = Header(None),
    user_id: Optional[int] = None,
    public_port: Optional[int] = None,
    db: Session = Depends(get_db)
):
    """列出域名路由。管理员可按 user_id 筛选，普通用户仅看自己的。"""
    user = _require_auth(authorization, db)
    q = db.query(DomainRoute)
    if user.role != UserRole.ADMIN:
        q = q.filter(DomainRoute.user_id == user.id)
    elif user_id:
        q = q.filter(DomainRoute.user_id == user_id)
    if public_port:
        q = q.filter(DomainRoute.public_port == public_port)

    routes = q.order_by(DomainRoute.created_at.desc()).all()
    return [
        DomainRouteResponse(
            id=r.id, subdomain=r.subdomain, full_domain=r.full_domain,
            token_id=r.token_id, service_protocol=r.service_protocol,
            public_port=r.public_port, backend_ip=r.backend_ip, backend_port=r.backend_port,
            description=r.description, bandwidth_limit_kbps=r.bandwidth_limit_kbps,
            max_connections=r.max_connections, current_connections=r.current_connections,
            total_bytes_in=r.total_bytes_in, total_bytes_out=r.total_bytes_out,
            status=r.status.value, expires_at=r.expires_at, last_used_at=r.last_used_at,
            created_at=r.created_at,
        ) for r in routes
    ]


@router.patch("/{route_id}", response_model=DomainRouteResponse)
async def update_domain_route(
    route_id: int,
    data: DomainRouteUpdate,
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    user = _require_auth(authorization, db)
    route = db.query(DomainRoute).filter(DomainRoute.id == route_id).first()
    if not route:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="路由不存在")
    if user.role != UserRole.ADMIN and route.user_id != user.id:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="无权修改")

    if data.token_id is not None:
        _validate_token_owner(db, data.token_id, user)
        route.token_id = data.token_id
    if data.description is not None:
        route.description = data.description
    if data.bandwidth_limit_kbps is not None:
        route.bandwidth_limit_kbps = data.bandwidth_limit_kbps
    if data.max_connections is not None:
        route.max_connections = data.max_connections
    if data.backend_ip is not None:
        route.backend_ip = data.backend_ip
    if data.backend_port is not None:
        route.backend_port = data.backend_port
    if data.status is not None:
        route.status = DomainRouteStatus(data.status)
    if data.expires_at is not None:
        route.expires_at = data.expires_at

    db.commit()
    db.refresh(route)

    return DomainRouteResponse(
        id=route.id, subdomain=route.subdomain, full_domain=route.full_domain,
        token_id=route.token_id, service_protocol=route.service_protocol,
        public_port=route.public_port, backend_ip=route.backend_ip, backend_port=route.backend_port,
        description=route.description, bandwidth_limit_kbps=route.bandwidth_limit_kbps,
        max_connections=route.max_connections, current_connections=route.current_connections,
        total_bytes_in=route.total_bytes_in, total_bytes_out=route.total_bytes_out,
        status=route.status.value, expires_at=route.expires_at, last_used_at=route.last_used_at,
        created_at=route.created_at,
    )


@router.delete("/{route_id}")
async def delete_domain_route(
    route_id: int,
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    user = _require_auth(authorization, db)
    route = db.query(DomainRoute).filter(DomainRoute.id == route_id).first()
    if not route:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="路由不存在")
    if user.role != UserRole.ADMIN and route.user_id != user.id:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="无权删除")

    db.delete(route)
    db.commit()
    return {"message": "已删除", "route_id": route_id}


@router.post("/batch", response_model=DomainBatchImportResponse)
async def batch_import(
    items: List[DomainBatchImportItem],
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """批量导入域名路由（管理员可用）"""
    user = _require_auth(authorization, db)
    if user.role != UserRole.ADMIN:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="仅管理员可批量导入")

    success = 0
    errors: List[str] = []
    for idx, item in enumerate(items):
        try:
            if not _subdomain_valid(item.subdomain):
                raise ValueError(f"子域名格式无效: {item.subdomain}")
            full_domain = _build_full_domain(item.subdomain)
            if db.query(DomainRoute).filter(
                (DomainRoute.subdomain == item.subdomain) | (DomainRoute.full_domain == full_domain)
            ).first():
                raise ValueError(f"域名已占用: {full_domain}")

            tk = db.query(AuthToken).filter(AuthToken.id == item.token_id).first()
            if not tk:
                raise ValueError(f"密钥ID不存在: {item.token_id}")

            route = DomainRoute(
                user_id=tk.user_id,
                token_id=item.token_id,
                subdomain=item.subdomain,
                full_domain=full_domain,
                service_protocol=item.service_protocol,
                public_port=item.public_port,
                backend_ip=item.backend_ip,
                backend_port=item.backend_port,
            )
            db.add(route)
            success += 1
        except Exception as e:
            errors.append(f"第{idx+1}条({item.subdomain}): {e}")

    db.commit()
    return DomainBatchImportResponse(success=success, failed=len(errors), errors=errors)


# ============================ nat_server 查询接口（无需 JWT，需 API Key） ============================

@router.post("/query", response_model=DomainRouteQueryResponse)
async def query_domain_route(
    request: Request,
    query: DomainRouteQuery,
    x_api_key: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """nat_server 通过域名+公网端口 查询转发目标

    校验流程：
    1. 校验 X-API-Key（数据库密钥优先，回退静态）
    2. 按 full_domain + public_port 查询 domain_routes
    3. 返回 token_id + backend_ip:port + 限速参数
    4. 更新 last_used_at
    """
    if not x_api_key:
        return DomainRouteQueryResponse(found=False, message="缺少 X-API-Key")

    # API Key 校验
    api_key_valid = False
    active_keys = db.query(ApiKey).filter(ApiKey.status == ApiKeyStatus.ACTIVE).all()
    for key in active_keys:
        if is_expired(key.expires_at):
            continue
        if verify_password(x_api_key, key.key_hash):
            api_key_valid = True
            key.last_used_at = datetime.now(timezone.utc)
            key.last_used_ip = request.client.host if request.client else None
            key.request_count = (key.request_count or 0) + 1
            db.commit()
            break
    if not api_key_valid and settings.TUNNEL_API_KEY and x_api_key == settings.TUNNEL_API_KEY:
        api_key_valid = True
    if not api_key_valid:
        return DomainRouteQueryResponse(found=False, message="无效的 API 密钥")

    # 查询域名路由
    route = db.query(DomainRoute).filter(
        DomainRoute.full_domain == query.domain,
        DomainRoute.public_port == query.public_port,
    ).first()

    if not route:
        return DomainRouteQueryResponse(found=False, message=f"未找到路由: {query.domain}:{query.public_port}")
    if route.status != DomainRouteStatus.ACTIVE:
        return DomainRouteQueryResponse(found=False, message=f"路由已禁用: {query.domain}")
    if is_expired(route.expires_at):
        return DomainRouteQueryResponse(found=False, message=f"路由已过期: {query.domain}")

    route.last_used_at = datetime.now(timezone.utc)
    db.commit()

    return DomainRouteQueryResponse(
        found=True,
        token_id=route.token_id,
        user_id=route.user_id,
        backend_ip=route.backend_ip,
        backend_port=route.backend_port,
        service_protocol=route.service_protocol,
        bandwidth_limit_kbps=route.bandwidth_limit_kbps,
        max_connections=route.max_connections,
        message="查询成功",
    )
