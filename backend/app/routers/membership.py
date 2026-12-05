from datetime import datetime, timedelta, timezone
from fastapi import APIRouter, Depends, HTTPException, status, Header
from sqlalchemy.orm import Session
from typing import Optional

from ..database import get_db
from ..models.user import User, UserStatus, UserRole
from ..models.membership import (
    MembershipPlan, UserSubscription,
    PlanStatus, SubscriptionType, SubscriptionStatus,
)
from ..models.domain_route import DomainRoute, DomainRouteStatus
from ..schemas.membership import (
    PlanCreate, PlanUpdate, PlanResponse,
    SubscribeRequest, SubscriptionResponse, QuotaInfo,
)
from ..utils.security import verify_token
from ..utils.timeutil import is_expired

router = APIRouter(prefix="/api/membership", tags=["Membership"])


# ============================ 辅助函数 ============================

def _require_auth(authorization: Optional[str], db: Session) -> User:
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


def get_user_active_subscription(db: Session, user_id: int) -> Optional[UserSubscription]:
    """获取用户当前有效订阅（优先 active 且未过期的）"""
    subs = db.query(UserSubscription).filter(
        UserSubscription.user_id == user_id,
        UserSubscription.status == SubscriptionStatus.ACTIVE,
    ).order_by(UserSubscription.created_at.desc()).all()

    for sub in subs:
        if sub.is_active:
            return sub
    # 如果有过期的，标记 expired
    for sub in subs:
        if is_expired(sub.end_date):
            sub.status = SubscriptionStatus.EXPIRED
    db.commit()
    return None


def get_user_quota(db: Session, user_id: int) -> QuotaInfo:
    """获取用户当前配额（无订阅时回退免费版）"""
    sub = get_user_active_subscription(db, user_id)
    if not sub:
        # 回退免费版
        free_plan = db.query(MembershipPlan).filter(
            MembershipPlan.level == 0,
            MembershipPlan.status == PlanStatus.ACTIVE,
        ).first()
        if not free_plan:
            # 系统未初始化免费套餐，返回默认值
            return QuotaInfo(
                plan_level=0, plan_name="免费版", subscription_type="free",
                is_active=True, max_domains=1, max_connections=10, max_tunnels=1,
                bandwidth_limit_kbps=1024, daily_traffic_limit_mb=0,
                enable_domain_routing=True, enable_https=True, days_remaining=-1,
            )
        return QuotaInfo(
            plan_level=free_plan.level, plan_name=free_plan.name,
            subscription_type="free", is_active=True,
            max_domains=free_plan.max_domains, max_connections=free_plan.max_connections,
            max_tunnels=free_plan.max_tunnels, bandwidth_limit_kbps=free_plan.bandwidth_limit_kbps,
            daily_traffic_limit_mb=free_plan.daily_traffic_limit_mb,
            enable_domain_routing=free_plan.enable_domain_routing,
            enable_https=free_plan.enable_https, days_remaining=-1,
        )

    plan = sub.plan
    return QuotaInfo(
        plan_level=plan.level, plan_name=plan.name,
        subscription_type=sub.subscription_type.value, is_active=True,
        max_domains=plan.max_domains, max_connections=plan.max_connections,
        max_tunnels=plan.max_tunnels, bandwidth_limit_kbps=plan.bandwidth_limit_kbps,
        daily_traffic_limit_mb=plan.daily_traffic_limit_mb,
        enable_domain_routing=plan.enable_domain_routing,
        enable_https=plan.enable_https, days_remaining=sub.days_remaining,
    )


# ============================ 套餐管理（管理员）============================

@router.get("/plans", response_model=list[PlanResponse])
async def list_plans(
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """列出所有套餐（公开接口，登录用户可查看可购买的套餐）"""
    _require_auth(authorization, db)
    plans = db.query(MembershipPlan).order_by(MembershipPlan.level).all()
    return [PlanResponse(
        id=p.id, name=p.name, level=p.level, description=p.description,
        max_domains=p.max_domains, max_connections=p.max_connections,
        max_tunnels=p.max_tunnels, bandwidth_limit_kbps=p.bandwidth_limit_kbps,
        daily_traffic_limit_mb=p.daily_traffic_limit_mb,
        monthly_price=p.monthly_price, yearly_price=p.yearly_price,
        trial_days=p.trial_days, enable_domain_routing=p.enable_domain_routing,
        enable_custom_domain=p.enable_custom_domain, enable_https=p.enable_https,
        priority_support=p.priority_support, status=p.status.value,
        created_at=p.created_at,
    ) for p in plans]


@router.post("/plans", response_model=PlanResponse)
async def create_plan(
    data: PlanCreate,
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """创建套餐（管理员）"""
    user = _require_auth(authorization, db)
    if user.role != UserRole.ADMIN:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="仅管理员可创建套餐")

    existing = db.query(MembershipPlan).filter(
        (MembershipPlan.name == data.name) | (MembershipPlan.level == data.level)
    ).first()
    if existing:
        raise HTTPException(status_code=status.HTTP_409_CONFLICT, detail="套餐名称或等级已存在")

    plan = MembershipPlan(
        name=data.name, level=data.level, description=data.description,
        max_domains=data.max_domains, max_connections=data.max_connections,
        max_tunnels=data.max_tunnels, bandwidth_limit_kbps=data.bandwidth_limit_kbps,
        daily_traffic_limit_mb=data.daily_traffic_limit_mb,
        monthly_price=data.monthly_price, yearly_price=data.yearly_price,
        trial_days=data.trial_days, enable_domain_routing=data.enable_domain_routing,
        enable_custom_domain=data.enable_custom_domain, enable_https=data.enable_https,
        priority_support=data.priority_support,
    )
    db.add(plan)
    db.commit()
    db.refresh(plan)

    return PlanResponse(
        id=plan.id, name=plan.name, level=plan.level, description=plan.description,
        max_domains=plan.max_domains, max_connections=plan.max_connections,
        max_tunnels=plan.max_tunnels, bandwidth_limit_kbps=plan.bandwidth_limit_kbps,
        daily_traffic_limit_mb=plan.daily_traffic_limit_mb,
        monthly_price=plan.monthly_price, yearly_price=plan.yearly_price,
        trial_days=plan.trial_days, enable_domain_routing=plan.enable_domain_routing,
        enable_custom_domain=plan.enable_custom_domain, enable_https=plan.enable_https,
        priority_support=plan.priority_support, status=plan.status.value,
        created_at=plan.created_at,
    )


@router.patch("/plans/{plan_id}", response_model=PlanResponse)
async def update_plan(
    plan_id: int,
    data: PlanUpdate,
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """修改套餐（管理员）"""
    user = _require_auth(authorization, db)
    if user.role != UserRole.ADMIN:
        raise HTTPException(status_code=status.HTTP_403_FORBIDDEN, detail="仅管理员可修改套餐")

    plan = db.query(MembershipPlan).filter(MembershipPlan.id == plan_id).first()
    if not plan:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="套餐不存在")

    for field, val in data.dict(exclude_unset=True).items():
        if field == "status":
            plan.status = PlanStatus(val)
        elif hasattr(plan, field):
            setattr(plan, field, val)

    db.commit()
    db.refresh(plan)

    return PlanResponse(
        id=plan.id, name=plan.name, level=plan.level, description=plan.description,
        max_domains=plan.max_domains, max_connections=plan.max_connections,
        max_tunnels=plan.max_tunnels, bandwidth_limit_kbps=plan.bandwidth_limit_kbps,
        daily_traffic_limit_mb=plan.daily_traffic_limit_mb,
        monthly_price=plan.monthly_price, yearly_price=plan.yearly_price,
        trial_days=plan.trial_days, enable_domain_routing=plan.enable_domain_routing,
        enable_custom_domain=plan.enable_custom_domain, enable_https=plan.enable_https,
        priority_support=plan.priority_support, status=plan.status.value,
        created_at=plan.created_at,
    )


# ============================ 订阅管理（用户）============================

@router.get("/subscription", response_model=SubscriptionResponse)
async def get_my_subscription(
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """查看当前用户的订阅信息"""
    user = _require_auth(authorization, db)
    sub = get_user_active_subscription(db, user.id)

    if not sub:
        # 免费版
        free_plan = db.query(MembershipPlan).filter(
            MembershipPlan.level == 0,
            MembershipPlan.status == PlanStatus.ACTIVE,
        ).first()
        if not free_plan:
            raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="系统未配置免费套餐")
        return SubscriptionResponse(
            id=0, plan_id=free_plan.id, plan_name=free_plan.name,
            plan_level=free_plan.level, subscription_type="free",
            status="active", start_date=datetime.now(timezone.utc),
            end_date=None, auto_renew=False, days_remaining=-1,
            max_domains=free_plan.max_domains, max_connections=free_plan.max_connections,
            max_tunnels=free_plan.max_tunnels, bandwidth_limit_kbps=free_plan.bandwidth_limit_kbps,
            daily_traffic_limit_mb=free_plan.daily_traffic_limit_mb,
            enable_domain_routing=free_plan.enable_domain_routing,
            enable_https=free_plan.enable_https,
        )

    plan = sub.plan
    return SubscriptionResponse(
        id=sub.id, plan_id=plan.id, plan_name=plan.name, plan_level=plan.level,
        subscription_type=sub.subscription_type.value, status=sub.status.value,
        start_date=sub.start_date, end_date=sub.end_date, auto_renew=sub.auto_renew,
        days_remaining=sub.days_remaining,
        max_domains=plan.max_domains, max_connections=plan.max_connections,
        max_tunnels=plan.max_tunnels, bandwidth_limit_kbps=plan.bandwidth_limit_kbps,
        daily_traffic_limit_mb=plan.daily_traffic_limit_mb,
        enable_domain_routing=plan.enable_domain_routing,
        enable_https=plan.enable_https,
    )


@router.post("/subscribe", response_model=SubscriptionResponse)
async def subscribe(
    data: SubscribeRequest,
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """订阅/升级套餐

    流程：
    1. 校验套餐存在且启用
    2. 校验订阅类型与套餐兼容（免费版只能 free，试用只能 trial）
    3. 旧订阅标记 cancelled
    4. 创建新订阅，计算到期时间
    """
    user = _require_auth(authorization, db)

    plan = db.query(MembershipPlan).filter(
        MembershipPlan.id == data.plan_id,
        MembershipPlan.status == PlanStatus.ACTIVE,
    ).first()
    if not plan:
        raise HTTPException(status_code=status.HTTP_404_NOT_FOUND, detail="套餐不存在或已下架")

    sub_type = SubscriptionType(data.subscription_type)

    # 校验兼容性
    if sub_type == SubscriptionType.FREE and plan.level != 0:
        raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="仅免费版可使用 free 订阅")
    if sub_type == SubscriptionType.TRIAL and plan.trial_days == 0:
        raise HTTPException(status_code=status.HTTP_400_BAD_REQUEST, detail="该套餐不支持试用")

    # 检查是否已有试用记录（每人每套餐只能试用一次）
    if sub_type == SubscriptionType.TRIAL:
        existing_trial = db.query(UserSubscription).filter(
            UserSubscription.user_id == user.id,
            UserSubscription.subscription_type == SubscriptionType.TRIAL,
            UserSubscription.plan_id == plan.id,
        ).first()
        if existing_trial:
            raise HTTPException(status_code=status.HTTP_409_CONFLICT, detail="该套餐已试用过")

    # 取消旧订阅
    old_subs = db.query(UserSubscription).filter(
        UserSubscription.user_id == user.id,
        UserSubscription.status == SubscriptionStatus.ACTIVE,
    ).all()
    for old in old_subs:
        old.status = SubscriptionStatus.CANCELLED

    # 计算到期时间
    now = datetime.now(timezone.utc)
    end_date = None
    if sub_type == SubscriptionType.TRIAL:
        end_date = now + timedelta(days=plan.trial_days)
    elif sub_type == SubscriptionType.MONTHLY:
        end_date = now + timedelta(days=30)
    elif sub_type == SubscriptionType.YEARLY:
        end_date = now + timedelta(days=365)

    new_sub = UserSubscription(
        user_id=user.id, plan_id=plan.id,
        subscription_type=sub_type, status=SubscriptionStatus.ACTIVE,
        start_date=now, end_date=end_date, auto_renew=False,
    )
    db.add(new_sub)
    db.commit()
    db.refresh(new_sub)

    return SubscriptionResponse(
        id=new_sub.id, plan_id=plan.id, plan_name=plan.name, plan_level=plan.level,
        subscription_type=new_sub.subscription_type.value, status=new_sub.status.value,
        start_date=new_sub.start_date, end_date=new_sub.end_date,
        auto_renew=new_sub.auto_renew, days_remaining=new_sub.days_remaining,
        max_domains=plan.max_domains, max_connections=plan.max_connections,
        max_tunnels=plan.max_tunnels, bandwidth_limit_kbps=plan.bandwidth_limit_kbps,
        daily_traffic_limit_mb=plan.daily_traffic_limit_mb,
        enable_domain_routing=plan.enable_domain_routing,
        enable_https=plan.enable_https,
    )


@router.get("/quota", response_model=QuotaInfo)
async def get_quota(
    authorization: Optional[str] = Header(None),
    db: Session = Depends(get_db)
):
    """查看当前用户配额信息"""
    user = _require_auth(authorization, db)
    return get_user_quota(db, user.id)
