from sqlalchemy import Column, Integer, String, DateTime, Enum as SQLEnum, Boolean
from sqlalchemy.sql import func
import enum
from ..database import Base

class CodePurpose(str, enum.Enum):
    REGISTER = "register"
    LOGIN = "login"
    RESET = "reset"

class VerificationCode(Base):
    __tablename__ = "verification_codes"
    
    id = Column(Integer, primary_key=True, index=True)
    phone = Column(String(20), nullable=False, index=True)
    code = Column(String(10), nullable=False)
    purpose = Column(SQLEnum(CodePurpose), nullable=False)
    expires_at = Column(DateTime(timezone=True), nullable=False)
    used = Column(Boolean, default=False, nullable=False)
    created_at = Column(DateTime(timezone=True), server_default=func.now())
    
    def __repr__(self):
        return f"<VerificationCode(id={self.id}, phone={self.phone}, purpose={self.purpose})>"
    
    @property
    def is_valid(self):
        from ..utils.timeutil import is_expired
        return not self.used and not is_expired(self.expires_at)