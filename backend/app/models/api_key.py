from sqlalchemy import Column, Integer, String, DateTime, Enum as SQLEnum, ForeignKey, Boolean, Text
from sqlalchemy.orm import relationship
from sqlalchemy.sql import func
import enum
from ..database import Base


class ApiKeyStatus(str, enum.Enum):
    ACTIVE = "active"
    DISABLED = "disabled"
    EXPIRED = "expired"


class ApiKey(Base):
    """API 密钥表：用于 nat_server -> 后端 API 调用鉴权

    设计说明：
    - 支持多密钥并行（灰度轮换：旧密钥 DISABLE 前先发布新密钥到 nat_server）
    - key_prefix 仅存前 8 位，用于日志展示和模糊查找；完整 key 仅创建时返回一次
    - rate_limit 为每分钟最大请求数，0=不限速
    - allowed_ips 为 JSON 字符串 ["1.2.3.4","5.6.7.0/24"]，空=不限IP
    """
    __tablename__ = "api_keys"

    id = Column(Integer, primary_key=True, index=True)
    name = Column(String(100), nullable=False, comment="密钥名称（如：生产-服务端A）")
    key_prefix = Column(String(16), nullable=False, index=True, comment="密钥前缀，用于日志展示")
    key_hash = Column(String(255), unique=True, nullable=False, index=True, comment="密钥 bcrypt 哈希")
    status = Column(SQLEnum(ApiKeyStatus), default=ApiKeyStatus.ACTIVE, nullable=False, index=True)
    description = Column(String(255), nullable=True, comment="描述")
    rate_limit = Column(Integer, default=0, nullable=False, comment="每分钟最大请求数，0=不限速")
    allowed_ips = Column(Text, nullable=True, comment="允许调用IP列表JSON，空=不限")
    expires_at = Column(DateTime(timezone=True), nullable=True, comment="过期时间，NULL=永不过期")
    last_used_at = Column(DateTime(timezone=True), nullable=True, comment="最后使用时间")
    last_used_ip = Column(String(45), nullable=True, comment="最后使用IP")
    request_count = Column(Integer, default=0, nullable=False, comment="累计调用次数")
    created_by = Column(Integer, ForeignKey("users.id"), nullable=True, comment="创建者用户ID")
    created_at = Column(DateTime(timezone=True), server_default=func.now(), comment="创建时间")
    updated_at = Column(DateTime(timezone=True), server_default=func.now(), onupdate=func.now(), comment="更新时间")

    creator = relationship("User", backref="api_keys")

    def __repr__(self):
        return f"<ApiKey(id={self.id}, name={self.name}, status={self.status})>"

    @property
    def is_active(self):
        from ..utils.timeutil import is_expired
        if self.status != ApiKeyStatus.ACTIVE:
            return False
        if is_expired(self.expires_at):
            return False
        return True
