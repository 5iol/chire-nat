from pydantic import BaseModel
from datetime import datetime
from typing import Optional


# ============================ 套餐定义 ============================

class PlanCreate(BaseModel):
    """创建套餐（管理员）"""
    name: str
    level: int
    description: Optional[str] = None
    max_domains: int = 1
    max_connections: int = 10
    max_tunnels: int = 1
    bandwidth_limit_kbps: int = 1024
    daily_traffic_limit_mb: int = 0
    monthly_price: int = 0   # 单位：分
    yearly_price: int = 0
    trial_days: int = 0
    enable_domain_routing: bool = True
    enable_custom_domain: bool = False
    enable_https: bool = True
    priority_support: bool = False


class PlanUpdate(BaseModel):
    """修改套餐（管理员）"""
    description: Optional[str] = None
    max_domains: Optional[int] = None
    max_connections: Optional[int] = None
    max_tunnels: Optional[int] = None
    bandwidth_limit_kbps: Optional[int] = None
    daily_traffic_limit_mb: Optional[int] = None
    monthly_price: Optional[int] = None
    yearly_price: Optional[int] = None
    trial_days: Optional[int] = None
    enable_domain_routing: Optional[bool] = None
    enable_custom_domain: Optional[bool] = None
    enable_https: Optional[bool] = None
    priority_support: Optional[bool] = None
    status: Optional[str] = None


class PlanResponse(BaseModel):
    id: int
    name: str
    level: int
    description: Optional[str]
    max_domains: int
    max_connections: int
    max_tunnels: int
    bandwidth_limit_kbps: int
    daily_traffic_limit_mb: int
    monthly_price: int
    yearly_price: int
    trial_days: int
    enable_domain_routing: bool
    enable_custom_domain: bool
    enable_https: bool
    priority_support: bool
    status: str
    created_at: datetime


# ============================ 订阅 ============================

class SubscribeRequest(BaseModel):
    """用户订阅/升级套餐"""
    plan_id: int
    subscription_type: str   # free/trial/monthly/yearly


class SubscriptionResponse(BaseModel):
    """用户当前订阅信息"""
    id: int
    plan_id: int
    plan_name: str
    plan_level: int
    subscription_type: str
    status: str
    start_date: datetime
    end_date: Optional[datetime]
    auto_renew: bool
    days_remaining: int       # -1=永久
    # 套餐配额
    max_domains: int
    max_connections: int
    max_tunnels: int
    bandwidth_limit_kbps: int
    daily_traffic_limit_mb: int
    enable_domain_routing: bool
    enable_https: bool


class QuotaInfo(BaseModel):
    """用户配额信息（供 nat_server 使用）"""
    plan_level: int
    plan_name: str
    subscription_type: str
    is_active: bool
    max_domains: int
    max_connections: int
    max_tunnels: int
    bandwidth_limit_kbps: int
    daily_traffic_limit_mb: int
    enable_domain_routing: bool
    enable_https: bool
    days_remaining: int
