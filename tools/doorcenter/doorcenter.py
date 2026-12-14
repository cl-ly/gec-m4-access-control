#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""门禁中控服务 doorcenter CLI 入口.

一个纯标准库进程同时承担:
  1) 8080 端口 TCP 网关: 承接板子(ESP8266)长连接, 协议与原 v4 服务端逐字节兼容
  2) 8081 端口 HTTP 后台: 网页登录后远程开门 / 查记录 / 管门卡 / 改后台密码
  3) SQLite 落库: 所有事件带 Asia/Shanghai 时间戳

运行:
  python3 doorcenter.py --db /var/lib/doorcenter/door.db --ui ./ui \
      --board-host 0.0.0.0 --board-port 8080 --http-host 127.0.0.1 --http-port 8081

仅重设后台密码:
  python3 doorcenter.py --db ... --password '新的后台密码' --set-password
"""

import argparse
import os
import sys
from http.server import ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

from server.auth import Auth  # noqa: E402
from server.config import DEFAULT_TRUST_PROXIES, VER, stamp  # noqa: E402
from server.gateway import BoardConn, BoardServer, Gateway, Registry  # noqa: E402
from server.storage import Store  # noqa: E402
from server.web import App, make_handler  # noqa: E402

__all__ = [
    "VER",
    "Store",
    "Auth",
    "BoardConn",
    "Registry",
    "Gateway",
    "BoardServer",
    "App",
    "make_handler",
    "main",
]


def _parse_csv(raw):
    items = [s.strip() for s in str(raw or "").split(",") if s.strip()]
    return frozenset(items)


def main(argv=None):
    ap = argparse.ArgumentParser(description="门禁中控服务 doorcenter")
    ap.add_argument("--db", default=os.environ.get("DOOR_DB", "/var/lib/doorcenter/door.db"))
    ap.add_argument("--ui", default=os.environ.get("DOOR_UI", os.path.join(HERE, "ui")))
    ap.add_argument("--board-host", default="0.0.0.0")
    ap.add_argument("--board-port", type=int, default=8080)
    ap.add_argument("--http-host", default="127.0.0.1")
    ap.add_argument("--http-port", type=int, default=8081)
    ap.add_argument("--base-path", default="")
    ap.add_argument("--password", default=os.environ.get("DOOR_WEB_PASSWORD", ""))
    ap.add_argument("--auth-file", default=os.environ.get("DOOR_AUTH_FILE", ""))
    ap.add_argument(
        "--trust-proxy",
        default=os.environ.get("DOOR_TRUST_PROXY", "127.0.0.1,::1"),
        help="允许采信 X-Real-IP / X-Forwarded-For 的反代 IP 列表 (逗号分隔)",
    )
    ap.add_argument(
        "--allow-remote-tcp-open",
        action="store_true",
        help="允许非本机 IP 直接通过板子 TCP 端口下发 OPEN/STATUS (默认仅限本机回环)",
    )
    ap.add_argument(
        "--tcp-cmd-token",
        default=os.environ.get("DOOR_TCP_TOKEN", ""),
        help="可选: 远程 TCP 下发 OPEN/STATUS 所需的口令",
    )
    ap.add_argument(
        "--board-log",
        action="store_true",
        help="把板子每一条上行原样写进日志, 用于排查协议问题",
    )
    ap.add_argument("--set-password", action="store_true")
    a = ap.parse_args(argv)

    store = Store(a.db)
    auth_file = a.auth_file or os.path.join(
        os.path.dirname(os.path.abspath(a.db)), "doorcenter-auth.json"
    )
    auth = Auth(auth_file)

    if a.set_password:
        if not a.password:
            ap.error("--set-password 需要同时给 --password")
        auth.set_password(a.password)
        stamp("后台密码已写入 %s" % auth_file)
        return 0

    if not auth.exists():
        init = a.password or ("door-" + os.urandom(3).hex())
        auth.set_password(init)
        stamp("首次启动, 已生成凭据文件 %s" % auth_file)
        stamp("初始后台密码: %s  (登录后请立即修改; 重启或重新部署都不会重置)" % init)
    else:
        stamp("沿用已有凭据文件 %s" % auth_file)

    trust_proxies = _parse_csv(a.trust_proxy) if a.trust_proxy is not None else DEFAULT_TRUST_PROXIES
    reg = Registry()
    gw = Gateway(
        store,
        reg,
        verbose=getattr(a, "board_log", False),
        allow_remote_tcp_open=getattr(a, "allow_remote_tcp_open", False),
        tcp_cmd_token=getattr(a, "tcp_cmd_token", ""),
    )
    app = App(store, auth, reg, gw, a.ui, a.base_path, trust_proxies=trust_proxies)
    handler_cls = make_handler(app)

    board_srv = BoardServer(a.board_host, a.board_port, gw, reg)
    board_srv.start()
    httpd = ThreadingHTTPServer((a.http_host, a.http_port), handler_cls)
    httpd.daemon_threads = True
    stamp(
        "http api on %s:%d base=%r ui=%s"
        % (a.http_host, a.http_port, app.base, a.ui)
    )
    store.add_event("system", "INFO", detail="service start ver=%s" % VER)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        stamp("bye")
    finally:
        board_srv.stop()
        httpd.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
