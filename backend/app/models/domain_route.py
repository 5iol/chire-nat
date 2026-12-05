from sqlalchemy import Column, Integer, String, DateTime, Enum as SQLEnum, ForeignKey, Boolean, JSON
from sqlalchemy.orm import relationship
from sqlalchemy.sql import func
import enum
from ..database import Base


class DomainRouteStatus(str, enum.Enum):
    ACTIVE = "active"
    DISABLED = "disabled"


class DomainRoute(Base):
    """域名路由表：二级域名 → 认证密钥 → 内网IP的转发映射

    用途示例（TCP端口共享场景）：
        test1.chire.com → token_id=1 → 192.168.2.11:3306
        test2.chire.com → token_id=2 → 192.168.2.12:3306
    当外部访问服务端公网端口（如 3306）时：
      1. TLS 协议通过 SNI 提取访问的子域名
      2. HTTP 协议通过 Host 头提取
      3. 查 domain_routes 匹配 token_id → 找到对应 ClientTunnel
      4. 转发到该隧道下的客户端本地服务
    """
    __tablename__ = "domain_routes"

    id = Column(Integer, primary_key=True, index=True)
    user_id = Column(Integer, ForeignKey("users.id"), nullable=False, index=True, comment="所属用户")
    token_id = Column(Integer, ForeignKey("auth_tokens.id"), nullable=False, index=True, comment="绑定的隧道密钥ID（决定发往哪个客户端隧道）")
    subdomain = Column(String(100), unique=True, nullable=False, index=True, comment="子域名前缀，如 test1（不含主域名部分）")
    full_domain = Column(String(200), unique=True, nullable=False, index=True, comment="完整域名，如 test1.chire.com")
    service_protocol = Column(String(20), nullable=False, default="tcp", comment="服务协议：tcp/http/https/mysql")
    public_port = Column(Integer, nullable=False, index=True, comment="服务端公网监听端口（共享端口）")
    backend_ip = Column(String(45), nullable=False, comment="内网被转发服务IP（客户端所在内网IP），如 192.168.2.11")
    backend_port = Column(Integer, nullable=False, comment="内网被转发服务端口，如 3306")
    description = Column(String(255), nullable=True, comment="说明")
    bandwidth_limit_kbps = Column(Integer, default=0, nullable=False, comment="带宽上限(KB/s)，0=不限")
    max_connections = Column(Integer, default=0, nullable=False, comment="最大并发连接数，0=不限")
    current_connections = Column(Integer, default=0, nullable=False, comment="当前并发连接数（计数用）")
    total_bytes_in = Column(Integer, default=0, nullable=False, comment="累计入流量（KB）")
    total_bytes_out = Column(Integer, default=0, nullable=False, comment="累计出流量（KB）")
    status = Column(SQLEnum(DomainRouteStatus), default=DomainRouteStatus.ACTIVE, nullable=False, index=True)
    expires_at = Column(DateTime(timezone=True), nullable=True, comment="过期时间，NULL=永久有效")
    last_used_at = Column(DateTime(timezone=True), nullable=True, comment="最后使用时间")
    created_at = Column(DateTime(timezone=True), server_default=func.now(), comment="创建时间")
    updated_at = Column(DateTime(timezone=True), server_default=func.now(), onupdate=func.now(), comment="更新时间")

    user = relationship("User", backref="domain_routes")
    auth_token = relationship("AuthToken", backref="domain_routes")

    def __repr__(self):
        return f"<DomainRoute(id={self.id}, full_domain={self.full_domain}, backend={self.backend_ip}:{self.backend_port})>"

    @property
    def is_active(self):
        from ..utils.timeutil import is_expired
        if self.status != DomainRouteStatus.ACTIVE:
            return False
        if is_expired(self.expires_at):
            return False
        return True
