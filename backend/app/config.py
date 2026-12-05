import os
from pathlib import Path
from pydantic_settings import BaseSettings

class Settings(BaseSettings):
    HOST: str = "0.0.0.0"
    PORT: int = 8000
    DEBUG: bool = True

    # MySQL 8 连接配置
    DATABASE_URL: str = "mysql+pymysql://root:12345678@49.233.35.209:3306/nat_gateway?charset=utf8mb4"
    DB_POOL_SIZE: int = 10
    DB_MAX_OVERFLOW: int = 20
    DB_POOL_RECYCLE: int = 3600

    SECRET_KEY: str = "your-secret-key-change-in-production"
    ACCESS_TOKEN_EXPIRE_MINUTES: int = 30
    REFRESH_TOKEN_EXPIRE_DAYS: int = 7

    TUNNEL_SERVER_URL: str = "http://localhost:9000"
    # 兼容旧配置：当数据库无 api_keys 表或查询失败时回退到此密钥
    TUNNEL_API_KEY: str = "your-tunnel-api-key"

    # API Key 配置
    API_KEY_PREFIX: str = "cn_"          # 密钥前缀，便于识别
    API_KEY_LENGTH: int = 48             # 密钥随机部分长度
    API_KEY_DEFAULT_RATE_LIMIT: int = 0  # 默认限速（每分钟请求数，0=不限）

    BASE_DOMAIN: str = "chirenat.com"
    DNS_SERVER: str = "8.8.8.8"

    SMS_PROVIDER: str = "local"
    SMS_SIGN_NAME: str = "ChireNat"
    SMS_TEMPLATE_CODE: str = "SMS_123456789"

    PORT_START: int = 10000
    PORT_END: int = 65000

    class Config:
        env_file = Path(__file__).parent.parent / ".env"

settings = Settings()