from pydantic import BaseModel, EmailStr
from datetime import datetime
from typing import Optional

class UserCreate(BaseModel):
    username: str
    password: str
    phone: str
    email: Optional[EmailStr] = None
    verification_code: str

class UserLogin(BaseModel):
    username: str
    password: str

class UserPhoneLogin(BaseModel):
    phone: str
    verification_code: str

class UserResponse(BaseModel):
    id: int
    username: str
    phone: str
    email: Optional[str] = None
    status: str
    role: str
    created_at: datetime
    
    class Config:
        from_attributes = True

class UserUpdate(BaseModel):
    email: Optional[EmailStr] = None
    password: Optional[str] = None

class TokenResponse(BaseModel):
    access_token: str
    refresh_token: str
    token_type: str = "bearer"
    user: UserResponse