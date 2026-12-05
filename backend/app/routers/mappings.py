from fastapi import APIRouter, Depends, HTTPException, status
from sqlalchemy.orm import Session
from datetime import datetime, timedelta, timezone
from typing import Optional

from ..database import get_db
from ..models.user import User, UserStatus
from ..models.mapping import PortMapping, ProtocolType, MappingStatus
from ..models.subdomain import Subdomain, SubdomainStatus
from ..models.order import Order, OrderStatus, PlanType
from ..schemas.mapping import PortMappingCreate, PortMappingUpdate, PortMappingResponse
from ..schemas.mapping import SubdomainCreate, SubdomainUpdate, SubdomainResponse
from ..schemas.mapping import OrderCreate, OrderResponse
from ..utils.security import verify_token, generate_order_no
from ..config import settings

router = APIRouter(prefix="/api", tags=["Mappings & Subdomains"])

async def get_current_user(authorization: Optional[str] = None, db: Session = Depends(get_db)) -> User:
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

def get_next_available_port(db: Session) -> int:
    used_ports = db.query(PortMapping.tunnel_port).filter(
        PortMapping.status == MappingStatus.ACTIVE
    ).all()
    used_port_set = {p[0] for p in used_ports}
    
    for port in range(settings.PORT_START, settings.PORT_END + 1):
        if port not in used_port_set:
            return port
    
    raise HTTPException(
        status_code=status.HTTP_503_SERVICE_UNAVAILABLE,
        detail="没有可用的端口"
    )

@router.get("/mappings", response_model=list[PortMappingResponse])
async def list_mappings(
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    mappings = db.query(PortMapping).filter(PortMapping.user_id == current_user.id).all()
    return [PortMappingResponse.model_validate(m) for m in mappings]

@router.post("/mappings", response_model=PortMappingResponse)
async def create_mapping(
    mapping_data: PortMappingCreate,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    tunnel_port = get_next_available_port(db)
    
    new_mapping = PortMapping(
        user_id=current_user.id,
        name=mapping_data.name,
        tunnel_port=tunnel_port,
        local_host=mapping_data.local_host,
        local_port=mapping_data.local_port,
        protocol=ProtocolType(mapping_data.protocol)
    )
    db.add(new_mapping)
    db.commit()
    db.refresh(new_mapping)
    
    return PortMappingResponse.model_validate(new_mapping)

@router.put("/mappings/{mapping_id}", response_model=PortMappingResponse)
async def update_mapping(
    mapping_id: int,
    mapping_data: PortMappingUpdate,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    mapping = db.query(PortMapping).filter(
        PortMapping.id == mapping_id,
        PortMapping.user_id == current_user.id
    ).first()
    
    if not mapping:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="映射不存在"
        )
    
    if mapping_data.name is not None:
        mapping.name = mapping_data.name
    if mapping_data.local_host is not None:
        mapping.local_host = mapping_data.local_host
    if mapping_data.local_port is not None:
        mapping.local_port = mapping_data.local_port
    if mapping_data.protocol is not None:
        mapping.protocol = ProtocolType(mapping_data.protocol)
    if mapping_data.status is not None:
        mapping.status = MappingStatus(mapping_data.status)
    
    db.commit()
    db.refresh(mapping)
    
    return PortMappingResponse.model_validate(mapping)

@router.delete("/mappings/{mapping_id}")
async def delete_mapping(
    mapping_id: int,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    mapping = db.query(PortMapping).filter(
        PortMapping.id == mapping_id,
        PortMapping.user_id == current_user.id
    ).first()
    
    if not mapping:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="映射不存在"
        )
    
    subdomains = db.query(Subdomain).filter(Subdomain.mapping_id == mapping_id).all()
    for sub in subdomains:
        sub.status = SubdomainStatus.INACTIVE
    
    mapping.status = MappingStatus.INACTIVE
    db.commit()
    
    return {"message": "映射已删除"}

@router.get("/subdomains", response_model=list[SubdomainResponse])
async def list_subdomains(
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    subdomains = db.query(Subdomain).filter(Subdomain.user_id == current_user.id).all()
    return [
        SubdomainResponse(
            id=s.id,
            subdomain=s.subdomain,
            full_domain=f"{s.subdomain}.{settings.BASE_DOMAIN}",
            mapping_id=s.mapping_id,
            ssl_enabled=s.ssl_enabled,
            status=s.status.value,
            created_at=s.created_at
        )
        for s in subdomains
    ]

@router.post("/subdomains", response_model=SubdomainResponse)
async def create_subdomain(
    subdomain_data: SubdomainCreate,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    existing = db.query(Subdomain).filter(Subdomain.subdomain == subdomain_data.subdomain).first()
    if existing:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="子域名已被占用"
        )
    
    valid_chars = set("abcdefghijklmnopqrstuvwxyz0123-")
    if not all(c in valid_chars for c in subdomain_data.subdomain.lower()):
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="子域名只能包含字母、数字和连字符"
        )
    
    new_subdomain = Subdomain(
        user_id=current_user.id,
        subdomain=subdomain_data.subdomain.lower(),
        mapping_id=subdomain_data.mapping_id,
        ssl_enabled=subdomain_data.ssl_enabled
    )
    db.add(new_subdomain)
    db.commit()
    db.refresh(new_subdomain)
    
    return SubdomainResponse(
        id=new_subdomain.id,
        subdomain=new_subdomain.subdomain,
        full_domain=f"{new_subdomain.subdomain}.{settings.BASE_DOMAIN}",
        mapping_id=new_subdomain.mapping_id,
        ssl_enabled=new_subdomain.ssl_enabled,
        status=new_subdomain.status.value,
        created_at=new_subdomain.created_at
    )

@router.put("/subdomains/{subdomain_id}", response_model=SubdomainResponse)
async def update_subdomain(
    subdomain_id: int,
    subdomain_data: SubdomainUpdate,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    subdomain = db.query(Subdomain).filter(
        Subdomain.id == subdomain_id,
        Subdomain.user_id == current_user.id
    ).first()
    
    if not subdomain:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="子域名不存在"
        )
    
    if subdomain_data.mapping_id is not None:
        subdomain.mapping_id = subdomain_data.mapping_id
    if subdomain_data.ssl_enabled is not None:
        subdomain.ssl_enabled = subdomain_data.ssl_enabled
    if subdomain_data.status is not None:
        subdomain.status = SubdomainStatus(subdomain_data.status)
    
    db.commit()
    db.refresh(subdomain)
    
    return SubdomainResponse(
        id=subdomain.id,
        subdomain=subdomain.subdomain,
        full_domain=f"{subdomain.subdomain}.{settings.BASE_DOMAIN}",
        mapping_id=subdomain.mapping_id,
        ssl_enabled=subdomain.ssl_enabled,
        status=subdomain.status.value,
        created_at=subdomain.created_at
    )

@router.delete("/subdomains/{subdomain_id}")
async def delete_subdomain(
    subdomain_id: int,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    subdomain = db.query(Subdomain).filter(
        Subdomain.id == subdomain_id,
        Subdomain.user_id == current_user.id
    ).first()
    
    if not subdomain:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="子域名不存在"
        )
    
    subdomain.status = SubdomainStatus.INACTIVE
    db.commit()
    
    return {"message": "子域名已释放"}

@router.get("/orders", response_model=list[OrderResponse])
async def list_orders(
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    orders = db.query(Order).filter(Order.user_id == current_user.id).all()
    return [OrderResponse.model_validate(o) for o in orders]

@router.post("/orders", response_model=OrderResponse)
async def create_order(
    order_data: OrderCreate,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    order_no = generate_order_no()
    
    plan = PlanType(order_data.plan_type)
    duration_days = {
        PlanType.BASIC: 30,
        PlanType.PRO: 365,
        PlanType.ENTERPRISE: 365
    }.get(plan, 30)
    
    start_date = datetime.now().date()
    end_date = start_date + timedelta(days=duration_days)
    
    new_order = Order(
        user_id=current_user.id,
        order_no=order_no,
        plan_type=plan,
        status=OrderStatus.PENDING,
        amount=order_data.amount,
        start_date=start_date,
        end_date=end_date
    )
    db.add(new_order)
    db.commit()
    db.refresh(new_order)
    
    return OrderResponse.model_validate(new_order)

@router.get("/orders/{order_id}", response_model=OrderResponse)
async def get_order(
    order_id: int,
    current_user: User = Depends(get_current_user),
    db: Session = Depends(get_db)
):
    order = db.query(Order).filter(
        Order.id == order_id,
        Order.user_id == current_user.id
    ).first()
    
    if not order:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="订单不存在"
        )
    
    return OrderResponse.model_validate(order)