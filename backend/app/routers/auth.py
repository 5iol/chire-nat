from fastapi import APIRouter, Depends, HTTPException, status
from sqlalchemy.orm import Session
from datetime import datetime, timedelta, timezone
from typing import Optional
from datetime import datetime
from ..database import get_db
from ..models.user import User, UserStatus
from ..models.verification_code import VerificationCode, CodePurpose
from ..schemas.user import UserCreate, UserLogin, UserPhoneLogin, UserResponse, TokenResponse
from ..schemas.auth import SendCodeRequest, VerifyCodeRequest, VerifyCodeResponse, RefreshTokenRequest
from ..utils.security import hash_password, verify_password, create_access_token, create_refresh_token, generate_verification_code
from ..utils.timeutil import is_expired

router = APIRouter(prefix="/api/auth", tags=["Authentication"])

@router.post("/send-code")
async def send_verification_code(request: SendCodeRequest, db: Session = Depends(get_db)):
    code = generate_verification_code()
    
    new_code = VerificationCode(
        phone=request.phone,
        code=code,
        purpose=request.purpose,
        expires_at=datetime.now(timezone.utc) + timedelta(minutes=5)
    )
    db.add(new_code)
    db.commit()
    
    # 在实际生产环境中，这里应该调用 SMS 服务发送验证码
    # 开发模式下，直接返回验证码
    return {
        "message": "验证码已发送",
        "debug_code": code  # 仅开发模式使用
    }

@router.post("/verify-code", response_model=VerifyCodeResponse)
async def verify_verification_code(request: VerifyCodeRequest, db: Session = Depends(get_db)):
    code = db.query(VerificationCode).filter(
        VerificationCode.phone == request.phone,
        VerificationCode.code == request.code,
        VerificationCode.purpose == request.purpose,
        VerificationCode.used == False
    ).order_by(VerificationCode.created_at.desc()).first()
    
    if not code:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="验证码无效"
        )
    utc_now_naive = datetime.utcnow()
    expires_at = code.expires_at

    if expires_at is None:
        raise HTTPException(status_code=400, detail="验证码无效")

    # 如果是aware，转成naive UTC；已经naive直接用
    if expires_at.tzinfo is not None:
        expires_naive = expires_at.astimezone(timezone.utc).replace(tzinfo=None)
    else:
        expires_naive = expires_at

    if expires_naive < utc_now_naive:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="验证码已过期"
        )
    
    code.used = True
    db.commit()
    
    return VerifyCodeResponse(valid=True, message="验证码验证成功")

@router.post("/register", response_model=TokenResponse)
async def register_user(user_data: UserCreate, db: Session = Depends(get_db)):
    existing_user = db.query(User).filter(User.username == user_data.username).first()
    if existing_user:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="用户名已存在"
        )
    
    existing_phone = db.query(User).filter(User.phone == user_data.phone).first()
    if existing_phone:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="手机号已注册"
        )
    
    code = db.query(VerificationCode).filter(
        VerificationCode.phone == user_data.phone,
        VerificationCode.code == user_data.verification_code,
        VerificationCode.purpose == "register",
        VerificationCode.used == True
    ).order_by(VerificationCode.created_at.desc()).first()
    
    if not code:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="请先验证手机号"
        )
    
    new_user = User(
        username=user_data.username,
        password_hash=hash_password(user_data.password),
        phone=user_data.phone,
        email=user_data.email
    )
    db.add(new_user)
    db.commit()
    db.refresh(new_user)
    
    token_data = {"user_id": new_user.id, "username": new_user.username}
    access_token = create_access_token(data=token_data)
    refresh_token = create_refresh_token(data=token_data)
    
    return TokenResponse(
        access_token=access_token,
        refresh_token=refresh_token,
        user=UserResponse.model_validate(new_user)
    )

@router.post("/login", response_model=TokenResponse)
async def login_user(login_data: UserLogin, db: Session = Depends(get_db)):
    user = db.query(User).filter(User.username == login_data.username).first()
    
    if not user:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="用户名或密码错误"
        )
    
    if not verify_password(login_data.password, user.password_hash):
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="用户名或密码错误"
        )
    
    if user.status != UserStatus.ACTIVE:
        raise HTTPException(
            status_code=status.HTTP_403_FORBIDDEN,
            detail="账号已被禁用"
        )
    
    token_data = {"user_id": user.id, "username": user.username}
    access_token = create_access_token(data=token_data)
    refresh_token = create_refresh_token(data=token_data)
    
    return TokenResponse(
        access_token=access_token,
        refresh_token=refresh_token,
        user=UserResponse.model_validate(user)
    )

@router.post("/phone-login", response_model=TokenResponse)
async def login_by_phone(login_data: UserPhoneLogin, db: Session = Depends(get_db)):
    code = db.query(VerificationCode).filter(
        VerificationCode.phone == login_data.phone,
        VerificationCode.code == login_data.verification_code,
        VerificationCode.purpose == "login",
        VerificationCode.used == False
    ).order_by(VerificationCode.created_at.desc()).first()
    
    if not code:
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="验证码无效"
        )
    
    if is_expired(code.expires_at):
        raise HTTPException(
            status_code=status.HTTP_400_BAD_REQUEST,
            detail="验证码已过期"
        )
    
    user = db.query(User).filter(User.phone == login_data.phone).first()
    if not user:
        raise HTTPException(
            status_code=status.HTTP_404_NOT_FOUND,
            detail="手机号未注册"
        )
    
    if user.status != UserStatus.ACTIVE:
        raise HTTPException(
            status_code=status.HTTP_403_FORBIDDEN,
            detail="账号已被禁用"
        )
    
    code.used = True
    db.commit()
    
    token_data = {"user_id": user.id, "username": user.username}
    access_token = create_access_token(data=token_data)
    refresh_token = create_refresh_token(data=token_data)
    
    return TokenResponse(
        access_token=access_token,
        refresh_token=refresh_token,
        user=UserResponse.model_validate(user)
    )

@router.post("/refresh-token")
async def refresh_token(request: RefreshTokenRequest, db: Session = Depends(get_db)):
    from ..utils.security import verify_token
    
    payload = verify_token(request.refresh_token)
    if not payload:
        raise HTTPException(
            status_code=status.HTTP_401_UNAUTHORIZED,
            detail="刷新令牌无效或已过期"
        )
    
    token_data = {
        "user_id": payload["user_id"],
        "username": payload["username"]
    }
    new_access_token = create_access_token(data=token_data)
    
    return {
        "access_token": new_access_token,
        "token_type": "bearer"
    }