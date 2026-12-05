from sqlalchemy import Column, Integer, String, DateTime, Enum as SQLEnum, ForeignKey, Boolean, Text
from sqlalchemy.orm import relationship
from sqlalchemy.sql import func
from datetime import datetime, timezone
import enum
from ..database import Base


class PlanLevel(int, enum.Enum):
    """套餐等级（数值越大权限越高）"""
    FREE = 0           # 免费版：永久免费，1 个二级域名
    BASIC = 1          # 基础版：包月/包年，5 个二级域名
    PRO = 2            # 专业版：包月/包年，20 个二级域名
    ENTERPRISE = 3     # 企业版：包月/包年，100 个二级域名


class PlanStatus(str, enum.Enum):
    ACTIVE = "active"
    DISABLED = "disabled"


class SubscriptionType(str, enum.Enum):
    """订阅类型"""
    FREE = "free"          # 免费永久
    TRIAL = "trial"        # 试用（7天）
    MONTHLY = "monthly"    # 包月
    YEARLY = "yearly"      # 包年


class SubscriptionStatus(str, enum.Enum):
    ACTIVE = "active"
    EXPIRED = "expired"
    CANCELLED = "cancelled"


class MembershipPlan(Base):
    """会员套餐定义表

    等级递进：
      FREE(0)      → 1 域名, 1Mbps, 10并发, 1隧道, 永久免费
      BASIC(1)     → 5 域名, 5Mbps, 50并发, 3隧道, 包月¥29/包年¥299
      PRO(2)       → 20 域名, 20Mbps, 200并发, 10隧道, 包月¥99/包年¥999
      ENTERPRISE(3)→ 100域名, 100Mbps, 1000并发, 50隧道, 包月¥499/包年¥4999
    """
    __tablename__ = "membership_plans"

    id = Column(Integer, primary_key=True, index=True)
    name = Column(String(50), nullable=False, unique=True, comment="套餐名称：免费版/基础版/专业版/企业版")
    level = Column(Integer, nullable=False, unique=True, comment="等级 0-3，数值越大权限越高")
    description = Column(Text, nullable=True, comment="套餐说明")

    # 资源配额
    max_domains = Column(Integer, nullable=False, default=1, comment="最大二级域名数")
    max_connections = Column(Integer, nullable=False, default=10, comment="最大并发连接数")
    max_tunnels = Column(Integer, nullable=False, default=1, comment="最大隧道数（客户端连接数）")
    bandwidth_limit_kbps = Column(Integer, nullable=False, default=1024, comment="带宽上限KB/s，0=不限")
    daily_traffic_limit_mb = Column(Integer, nullable=False, default=0, comment="每日流量上限MB，0=不限")

    # 计费
    monthly_price = Column(Integer, nullable=False, default=0, comment="月费（分），0=免费")
    yearly_price = Column(Integer, nullable=False, default=0, comment="年费（分），0=免费")
    trial_days = Column(Integer, nullable=False, default=0, comment="试用天数，0=无试用")

    # 功能开关
    enable_domain_routing = Column(Boolean, nullable=False, default=True, comment="是否支持域名路由（共享端口）")
    enable_custom_domain = Column(Boolean, nullable=False, default=False, comment="是否支持自定义域名")
    enable_https = Column(Boolean, nullable=False, default=True, comment="是否支持 HTTPS/SNI 路由")
    priority_support = Column(Boolean, nullable=False, default=False, comment="优先级支持（高优先级转发）")

    status = Column(SQLEnum(PlanStatus), default=PlanStatus.ACTIVE, nullable=False, comment="套餐状态")
    created_at = Column(DateTime(timezone=True), server_default=func.now())
    updated_at = Column(DateTime(timezone=True), server_default=func.now(), onupdate=func.now())

    subscriptions = relationship("UserSubscription", backref="plan")

    def __repr__(self):
        return f"<MembershipPlan(id={self.id}, name={self.name}, level={self.level})>"


class UserSubscription(Base):
    """用户订阅记录表

    每个用户同时只有一条 active 订阅。免费版 end_date=NULL（永久）。
    升级/降级时：旧订阅标记 cancelled，创建新订阅。
    """
    __tablename__ = "user_subscriptions"

    id = Column(Integer, primary_key=True, index=True)
    user_id = Column(Integer, ForeignKey("users.id"), nullable=False, index=True, comment="用户ID")
    plan_id = Column(Integer, ForeignKey("membership_plans.id"), nullable=False, index=True, comment="套餐ID")
    subscription_type = Column(SQLEnum(SubscriptionType), nullable=False, comment="订阅类型：free/trial/monthly/yearly")
    status = Column(SQLEnum(SubscriptionStatus), default=SubscriptionStatus.ACTIVE, nullable=False, index=True, comment="订阅状态")
    start_date = Column(DateTime(timezone=True), server_default=func.now(), nullable=False, comment="开始时间")
    end_date = Column(DateTime(timezone=True), nullable=True, comment="到期时间，NULL=永久（免费版）")
    auto_renew = Column(Boolean, default=False, nullable=False, comment="是否自动续费")
    order_id = Column(Integer, ForeignKey("orders.id"), nullable=True, comment="关联订单ID")
    created_at = Column(DateTime(timezone=True), server_default=func.now())
    updated_at = Column(DateTime(timezone=True), server_default=func.now(), onupdate=func.now())

    def __repr__(self):
        return f"<UserSubscription(id={self.id}, user_id={self.user_id}, plan_id={self.plan_id}, type={self.subscription_type})>"

    @property
    def is_active(self):
        from ..utils.timeutil import is_expired
        if self.status != SubscriptionStatus.ACTIVE:
            return False
        if is_expired(self.end_date):
            return False
        return True

    @property
    def days_remaining(self):
        """剩余天数（免费版返回 -1 表示永久）"""
        from ..utils.timeutil import as_naive_utc, utcnow_naive
        if not self.end_date:
            return -1
        delta = as_naive_utc(self.end_date) - utcnow_naive()
        return max(0, delta.days)
