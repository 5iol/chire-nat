"""时间工具：统一处理 naive/aware datetime，避免 MySQL 读回值与 UTC now 比较抛 TypeError。

背景：MySQL 的 DATETIME 列不存储时区。SQLAlchemy 写入 aware datetime（带 tzinfo）后，
读回时 tzinfo 被剥离成为 naive datetime。若直接与 datetime.now(timezone.utc)（aware）
比较，Python 会抛 TypeError: can't compare offset-naive and offset-aware datetimes，
导致接口 500。所有"过期判断"都应使用本模块的 is_expired()/utcnow_naive()。
"""
from datetime import datetime, timezone
from typing import Optional


def utcnow_naive() -> datetime:
    """返回 naive UTC 时间（与 MySQL DATETIME 读回值类型一致）。"""
    return datetime.now(timezone.utc).replace(tzinfo=None)


def as_naive_utc(dt: Optional[datetime]) -> Optional[datetime]:
    """把 datetime 规范化为 naive UTC；None 原样返回。

    - aware datetime -> 转到 UTC 后剥离 tzinfo
    - naive datetime -> 视为 UTC，原样返回
    """
    if dt is None:
        return None
    if dt.tzinfo is not None:
        return dt.astimezone(timezone.utc).replace(tzinfo=None)
    return dt


def is_expired(dt: Optional[datetime]) -> bool:
    """判断时间是否已过期；None 表示永不过期（返回 False）。"""
    if dt is None:
        return False
    return as_naive_utc(dt) < utcnow_naive()
