from pydantic import BaseModel
from datetime import datetime
from typing import Optional


class ApiKeyCreate(BaseModel):
    name: str
    description: Optional[str] = None
    rate_limit: int = 0
    allowed_ips: Optional[str] = None
    expires_at: Optional[datetime] = None


class ApiKeyResponse(BaseModel):
    id: int
    name: str
    key_prefix: str
    status: str
    description: Optional[str]
    rate_limit: int
    allowed_ips: Optional[str]
    expires_at: Optional[datetime]
    last_used_at: Optional[datetime]
    last_used_ip: Optional[str]
    request_count: int
    created_at: datetime


class ApiKeyCreateResponse(ApiKeyResponse):
    """创建时返回完整密钥（仅此一次）"""
    api_key: str


class ApiKeyVerifyRequest(BaseModel):
    """nat_server -> 后端 API Key 验证请求"""
    api_key: str
    client_ip: Optional[str] = None


class ApiKeyVerifyResponse(BaseModel):
    valid: bool
    rate_limit: int = 0
    message: str
