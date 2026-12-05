from sqlalchemy import Column, Integer, String, DateTime, Enum as SQLEnum, ForeignKey, Boolean
from sqlalchemy.orm import relationship
from sqlalchemy.sql import func
import enum
from ..database import Base

class SubdomainStatus(str, enum.Enum):
    ACTIVE = "active"
    INACTIVE = "inactive"

class Subdomain(Base):
    __tablename__ = "subdomains"
    
    id = Column(Integer, primary_key=True, index=True)
    user_id = Column(Integer, ForeignKey("users.id"), nullable=False, index=True)
    subdomain = Column(String(100), unique=True, nullable=False, index=True)
    mapping_id = Column(Integer, ForeignKey("port_mappings.id"), nullable=True)
    ssl_enabled = Column(Boolean, default=False, nullable=False)
    status = Column(SQLEnum(SubdomainStatus), default=SubdomainStatus.ACTIVE, nullable=False)
    created_at = Column(DateTime(timezone=True), server_default=func.now())
    
    user = relationship("User", backref="subdomains")
    
    def __repr__(self):
        return f"<Subdomain(id={self.id}, subdomain={self.subdomain})>"
    
    @property
    def is_active(self):
        return self.status == SubdomainStatus.ACTIVE
    
    @property
    def full_domain(self):
        from ..config import settings
        return f"{self.subdomain}.{settings.BASE_DOMAIN}"