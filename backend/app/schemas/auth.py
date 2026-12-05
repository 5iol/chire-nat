from pydantic import BaseModel
from datetime import datetime
from typing import Optional

class SendCodeRequest(BaseModel):
    phone: str
    purpose: str = "register"

class VerifyCodeRequest(BaseModel):
    phone: str
    code: str
    purpose: str = "register"

class VerifyCodeResponse(BaseModel):
    valid: bool
    message: str

class RefreshTokenRequest(BaseModel):
    refresh_token: str

class TunnelTokenCreate(BaseModel):
    description: Optional[str] = None

class TunnelTokenResponse(BaseModel):
    id: int
    token: str
    description: Optional[str]
    status: str
    expires_at: datetime
    last_used_at: Optional[datetime]
    created_at: datetime

class TokenVerifyRequest(BaseModel):
    token: str

class TokenVerifyResponse(BaseModel):
    valid: bool
    user_id: Optional[int] = None
    username: Optional[str] = None
    mappings: Optional[list] = None
    domain_routes: Optional[list] = None   # 该密钥绑定的域名路由（nat_server 用于 SNI/Host 分发）
    quota: Optional[dict] = None            # 用户套餐配额（nat_server 用于限流）
    message: str