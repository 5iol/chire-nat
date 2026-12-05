from pydantic import BaseModel
from datetime import datetime
from typing import Optional, List


class DomainRouteCreate(BaseModel):
    """创建域名路由（管理员/用户本人可用）"""
    subdomain: str
    token_id: int
    service_protocol: str = "tcp"
    public_port: int
    backend_ip: str
    backend_port: int
    description: Optional[str] = None
    bandwidth_limit_kbps: int = 0
    max_connections: int = 0
    expires_at: Optional[datetime] = None


class DomainRouteUpdate(BaseModel):
    """更新域名路由（允许改的字段）"""
    description: Optional[str] = None
    bandwidth_limit_kbps: Optional[int] = None
    max_connections: Optional[int] = None
    status: Optional[str] = None
    expires_at: Optional[datetime] = None
    backend_ip: Optional[str] = None
    backend_port: Optional[int] = None
    token_id: Optional[int] = None


class DomainRouteResponse(BaseModel):
    id: int
    subdomain: str
    full_domain: str
    token_id: int
    service_protocol: str
    public_port: int
    backend_ip: str
    backend_port: int
    description: Optional[str]
    bandwidth_limit_kbps: int
    max_connections: int
    current_connections: int
    total_bytes_in: int
    total_bytes_out: int
    status: str
    expires_at: Optional[datetime]
    last_used_at: Optional[datetime]
    created_at: datetime


class DomainRouteQuery(BaseModel):
    """nat_server -> 后端：根据域名和端口查询转发目标"""
    domain: str
    public_port: int
    client_ip: Optional[str] = None


class DomainRouteQueryResponse(BaseModel):
    """查询响应：告诉 nat_server 该域名应该发到哪个 token（即哪个客户端隧道）"""
    found: bool
    token_id: Optional[int] = None
    user_id: Optional[int] = None
    backend_ip: Optional[str] = None
    backend_port: Optional[int] = None
    service_protocol: Optional[str] = None
    bandwidth_limit_kbps: int = 0
    max_connections: int = 0
    message: str


class DomainBatchImportItem(BaseModel):
    subdomain: str
    token_id: int
    backend_ip: str
    backend_port: int
    service_protocol: str = "tcp"
    public_port: int


class DomainBatchImportResponse(BaseModel):
    success: int
    failed: int
    errors: List[str]
