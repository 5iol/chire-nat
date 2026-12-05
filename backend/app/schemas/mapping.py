from pydantic import BaseModel
from datetime import datetime
from typing import Optional

class PortMappingCreate(BaseModel):
    name: str
    local_host: str = "127.0.0.1"
    local_port: int
    protocol: str = "tcp"

class PortMappingUpdate(BaseModel):
    name: Optional[str] = None
    local_host: Optional[str] = None
    local_port: Optional[int] = None
    protocol: Optional[str] = None
    status: Optional[str] = None

class PortMappingResponse(BaseModel):
    id: int
    name: str
    tunnel_port: int
    local_host: str
    local_port: int
    protocol: str
    status: str
    created_at: datetime
    
    class Config:
        from_attributes = True

class SubdomainCreate(BaseModel):
    subdomain: str
    mapping_id: Optional[int] = None
    ssl_enabled: bool = False

class SubdomainUpdate(BaseModel):
    mapping_id: Optional[int] = None
    ssl_enabled: Optional[bool] = None
    status: Optional[str] = None

class SubdomainResponse(BaseModel):
    id: int
    subdomain: str
    full_domain: str
    mapping_id: Optional[int]
    ssl_enabled: bool
    status: str
    created_at: datetime
    
    class Config:
        from_attributes = True

class OrderCreate(BaseModel):
    plan_type: str
    amount: float

class OrderResponse(BaseModel):
    id: int
    order_no: str
    plan_type: str
    status: str
    amount: float
    start_date: Optional[str]
    end_date: Optional[str]
    created_at: datetime
    
    class Config:
        from_attributes = True