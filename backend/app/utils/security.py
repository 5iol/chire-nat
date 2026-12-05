from datetime import datetime, timedelta, timezone
from typing import Optional
from jose import jwt
import bcrypt
from ..config import settings


def hash_password(password: str) -> str:
    """密码哈希，原生bcrypt"""
    pw_bytes = password.encode("utf-8")
    salt = bcrypt.gensalt()
    return bcrypt.hashpw(pw_bytes, salt).decode("utf-8")


def verify_password(plain_password: str, hashed_password: str) -> bool:
    """校验密码"""
    try:
        pw_bytes = plain_password.encode("utf-8")
        hash_bytes = hashed_password.encode("utf-8")
        return bcrypt.checkpw(pw_bytes, hash_bytes)
    except (ValueError, TypeError):
        return False


def create_access_token(data: dict, expires_delta: Optional[timedelta] = None) -> str:
    to_encode = data.copy()
    if expires_delta:
        expire = datetime.now(timezone.utc) + expires_delta
    else:
        expire = datetime.now(timezone.utc) + timedelta(minutes=settings.ACCESS_TOKEN_EXPIRE_MINUTES)
    to_encode.update({"exp": expire})
    encoded_jwt = jwt.encode(to_encode, settings.SECRET_KEY, algorithm="HS256")
    return encoded_jwt


def create_refresh_token(data: dict) -> str:
    expires_delta = timedelta(days=settings.REFRESH_TOKEN_EXPIRE_DAYS)
    return create_access_token(data, expires_delta)


def verify_token(token: str) -> Optional[dict]:
    try:
        payload = jwt.decode(token, settings.SECRET_KEY, algorithms=["HS256"])
        return payload
    except jwt.ExpiredSignatureError:
        # 令牌过期
        return None
    except jwt.JWTError:
        # python-jose 所有 JWT 异常的基类（签名错误/格式错误/声明错误等）
        # 注意：python-jose 无 InvalidTokenError（那是 PyJWT 的异常），误用会抛 AttributeError 导致 500
        return None
    except Exception:
        # 兜底：任何未预期的解码异常都视为无效令牌，避免 500
        return None


def generate_tunnel_token() -> str:
    import secrets
    return secrets.token_hex(32)


def generate_order_no() -> str:
    import uuid
    import time
    return f"CH{int(time.time())}{uuid.uuid4().hex[:8].upper()}"


def generate_verification_code() -> str:
    import random
    return str(random.randint(100000, 999999))


def generate_api_key() -> tuple[str, str]:
    """生成 API Key，返回 (完整密钥, 前缀8位)"""
    import secrets
    random_part = secrets.token_urlsafe(settings.API_KEY_LENGTH)[:settings.API_KEY_LENGTH]
    full_key = f"{settings.API_KEY_PREFIX}{random_part}"
    prefix = full_key[:8]
    return full_key, prefix
