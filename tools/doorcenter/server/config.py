# -*- coding: utf-8 -*-
"""服务常量、时区与统一日志工具."""

from datetime import datetime, timedelta, timezone

VER = "v5"
ONLINE_WINDOW = 90.0       # 板子超过这么久没数据即判定离线
IDLE_REAP_SEC = 270.0      # 超过 3 倍心跳窗口静默则主动回收僵尸连接
MAX_BOARD_CONNS = 32       # 板子 TCP 网关并发连接上限, 防止 FD 耗尽
SESSION_TTL = 12 * 3600    # 后台登录有效期 (秒)
MAX_SESSIONS = 256         # 内存会话表上限
LOGIN_MAX_FAIL = 5         # 连续登录失败锁阈值
LOGIN_LOCK_SEC = 120       # 锁定时长 (秒)
MAX_FAIL_RECORDS = 1024    # 失败计数表上限
MAX_BODY = 64 * 1024       # HTTP 请求体上限
OPEN_ACK_WAIT = 4.0        # 远程开门等待板子回执 OK 的上限 (秒)
OPEN_TARGET_AGE = 25.0     # 仅向最近 25 s 内活跃连接下发 OPEN
MIN_UID_LEN = 4            # 门卡 UID 最小十六进制长度
MAX_UID_LEN = 32           # 门卡 UID 最大十六进制长度
ALLOWED_PWD_RESULTS = frozenset(("OK", "DENY", "LOCK"))
ALLOWED_CARD_RESULTS = frozenset(("OK", "DENY"))
ALLOWED_EVENT_KINDS = frozenset(("", "card", "password", "remote", "system", "admin"))
DEFAULT_TRUST_PROXIES = frozenset(("127.0.0.1", "::1"))
LOOPBACK_IPS = frozenset(("127.0.0.1", "::1"))


def _load_tz():
    try:
        from zoneinfo import ZoneInfo
        return ZoneInfo("Asia/Shanghai")
    except Exception:
        return timezone(timedelta(hours=8))


TZ = _load_tz()


def now_dt():
    return datetime.now(TZ)


def now_str():
    return now_dt().strftime("%Y-%m-%d %H:%M:%S")


def stamp(msg):
    print("%s %s" % (now_str(), msg), flush=True)
