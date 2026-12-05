from sqlalchemy import Column, Integer, String, DateTime, Enum as SQLEnum, ForeignKey
from sqlalchemy.orm import relationship
from sqlalchemy.sql import func
import enum
from ..database import Base

class ProtocolType(str, enum.Enum):
    TCP = "tcp"
    HTTP = "http"
    HTTPS = "https"

class MappingStatus(str, enum.Enum):
    ACTIVE = "active"
    INACTIVE = "inactive"

class PortMapping(Base):
    __tablename__ = "port_mappings"
    
    id = Column(Integer, primary_key=True, index=True)
    user_id = Column(Integer, ForeignKey("users.id"), nullable=False, index=True)
    name = Column(String(100), nullable=False)
    tunnel_port = Column(Integer, nullable=False, unique=True, index=True)
    local_host = Column(String(100), nullable=False, default="127.0.0.1")
    local_port = Column(Integer, nullable=False)
    protocol = Column(SQLEnum(ProtocolType), default=ProtocolType.TCP, nullable=False)
    status = Column(SQLEnum(MappingStatus), default=MappingStatus.ACTIVE, nullable=False)
    created_at = Column(DateTime(timezone=True), server_default=func.now())
    
    user = relationship("User", backref="port_mappings")
    subdomains = relationship("Subdomain", backref="port_mapping")
    
    def __repr__(self):
        return f"<PortMapping(id={self.id}, name={self.name}, tunnel_port={self.tunnel_port})>"
    
    @property
    def is_active(self):
        return self.status == MappingStatus.ACTIVE