from sqlalchemy import Column, Integer, String, DateTime, Enum as SQLEnum, ForeignKey, Boolean
from sqlalchemy.orm import relationship
from sqlalchemy.sql import func
import enum
from ..database import Base

class TokenStatus(str, enum.Enum):
    ACTIVE = "active"
    REVOKED = "revoked"

class AuthToken(Base):
    __tablename__ = "auth_tokens"
    
    id = Column(Integer, primary_key=True, index=True)
    user_id = Column(Integer, ForeignKey("users.id"), nullable=False, index=True)
    token = Column(String(128), unique=True, nullable=False, index=True)
    description = Column(String(255), nullable=True)
    status = Column(SQLEnum(TokenStatus), default=TokenStatus.ACTIVE, nullable=False)
    expires_at = Column(DateTime(timezone=True), nullable=False)
    last_used_at = Column(DateTime(timezone=True), nullable=True)
    created_at = Column(DateTime(timezone=True), server_default=func.now())
    
    user = relationship("User", backref="auth_tokens")
    
    def __repr__(self):
        return f"<AuthToken(id={self.id}, user_id={self.user_id})>"
    
    @property
    def is_active(self):
        from ..utils.timeutil import is_expired
        return (self.status == TokenStatus.ACTIVE and
                not is_expired(self.expires_at))