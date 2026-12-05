from fastapi import FastAPI
from fastapi.middleware.cors import CORSMiddleware
from contextlib import asynccontextmanager

from .config import settings
from .database import init_db
from .routers import auth_router, users_router, tunnels_router, mappings_router, api_keys_router, domain_routes_router, membership_router

@asynccontextmanager
async def lifespan(app: FastAPI):
    print("=" * 60)
    print("ChireNat API Server Starting...")
    print("=" * 60)
    
    init_db()
    
    yield
    
    print("ChireNat API Server Shutting Down...")

app = FastAPI(
    title="ChireNat API",
    description="ChireNat 内网穿透平台后端 API 服务",
    version="1.0.0",
    lifespan=lifespan
)

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)

app.include_router(auth_router)
app.include_router(users_router)
app.include_router(tunnels_router)
app.include_router(mappings_router)
app.include_router(api_keys_router)
app.include_router(domain_routes_router)
app.include_router(membership_router)

@app.get("/")
async def root():
    return {
        "name": "ChireNat API",
        "version": "1.0.0",
        "status": "running",
        "docs": "/docs"
    }

@app.get("/health")
async def health_check():
    return {
        "status": "healthy",
        "database": "connected"
    }

if __name__ == "__main__":
    import uvicorn
    uvicorn.run(
        "app.main:app",
        host=settings.HOST,
        port=settings.PORT,
        reload=settings.DEBUG
    )