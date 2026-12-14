# -*- coding: utf-8 -*-
"""HTTP 后台接口与静态页面服务."""

import json
import os
from http.cookies import SimpleCookie
from http.server import BaseHTTPRequestHandler
from urllib.parse import parse_qs, urlparse

from .config import (
    ALLOWED_EVENT_KINDS,
    DEFAULT_TRUST_PROXIES,
    MAX_BODY,
    SESSION_TTL,
    VER,
    now_str,
)


class App:
    """Web 处理器共享依赖容器."""

    def __init__(self, store, auth, reg, gw, ui_dir, base="", trust_proxies=None):
        self.store = store
        self.auth = auth
        self.reg = reg
        self.gw = gw
        self.ui_dir = ui_dir
        self.base = base.rstrip("/")
        self.trust_proxies = (
            frozenset(trust_proxies) if trust_proxies is not None else DEFAULT_TRUST_PROXIES
        )


def make_handler(app):
    """为指定 App 实例绑定独立的 HTTP 处理器子类, 避免全局类属性串扰."""

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        server_version = "doorcenter/" + VER
        app_ctx = app

        def log_message(self, fmt, *args):
            return

        def _client_ip(self):
            peer = self.client_address[0]
            if peer in self.app_ctx.trust_proxies:
                real_ip = (self.headers.get("X-Real-IP") or "").strip()
                if real_ip:
                    return real_ip[:64]
                xff = (self.headers.get("X-Forwarded-For") or "").strip()
                if xff:
                    first = xff.split(",")[0].strip()
                    if first:
                        return first[:64]
            return peer

        def _is_https(self):
            if self.client_address[0] in self.app_ctx.trust_proxies:
                proto = (self.headers.get("X-Forwarded-Proto") or "").strip().lower()
                if proto == "https":
                    return True
            return False

        def _cookie_header(self, value, max_age):
            path = (self.app_ctx.base + "/") if self.app_ctx.base else "/"
            parts = [
                "dc_sid=%s" % value,
                "Path=%s" % path,
                "Max-Age=%d" % int(max_age),
                "HttpOnly",
                "SameSite=Lax",
            ]
            if self._is_https():
                parts.append("Secure")
            return "; ".join(parts)

        def _origin_ok(self):
            origin = (self.headers.get("Origin") or "").strip()
            if not origin:
                return True
            host = (self.headers.get("Host") or "").strip().lower()
            if not host:
                return False
            parsed = urlparse(origin)
            return bool(parsed.netloc) and parsed.netloc.lower() == host

        def _send(self, code, body, ctype="application/json; charset=utf-8", extra=None):
            if isinstance(body, str):
                body = body.encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.send_header("Referrer-Policy", "no-referrer")
            self.send_header(
                "Content-Security-Policy",
                "default-src 'self'; img-src 'self' data:; style-src 'self'; "
                "script-src 'self'; connect-src 'self'; object-src 'none'; "
                "base-uri 'none'; frame-ancestors 'none'",
            )
            for k, v in (extra or {}).items():
                self.send_header(k, v)
            self.end_headers()
            if body:
                self.wfile.write(body)

        def _json(self, code, obj, extra=None):
            self._send(code, json.dumps(obj, ensure_ascii=False), extra=extra)

        def _cookie(self, name):
            ck = SimpleCookie()
            try:
                ck.load(self.headers.get("Cookie", ""))
            except Exception:
                return ""
            m = ck.get(name)
            return m.value if m else ""

        def _authed(self):
            return self.app_ctx.auth.check(self._cookie("dc_sid"))

        def _path(self):
            p = urlparse(self.path).path
            base = self.app_ctx.base
            if base and p.startswith(base):
                p = p[len(base):] or "/"
            return p

        def _body(self):
            try:
                n = int(self.headers.get("Content-Length") or 0)
            except ValueError:
                n = 0
            if n <= 0 or n > MAX_BODY:
                return {}
            raw = self.rfile.read(n)
            try:
                obj = json.loads(raw.decode("utf-8"))
            except Exception:
                return {}
            return obj if isinstance(obj, dict) else {}

        def _static(self, name, ctype):
            path = os.path.join(self.app_ctx.ui_dir, name)
            try:
                with open(path, "rb") as f:
                    data = f.read()
            except OSError:
                return self._send(404, "missing " + name, "text/plain; charset=utf-8")
            return self._send(200, data, ctype)

        def do_GET(self):
            p = self._path()
            qs = parse_qs(urlparse(self.path).query)
            if p in ("/", "/index.html"):
                return self._static("index.html", "text/html; charset=utf-8")
            if p == "/app.css":
                return self._static("app.css", "text/css; charset=utf-8")
            if p == "/app.js":
                return self._static("app.js", "application/javascript; charset=utf-8")
            if p == "/favicon.ico":
                return self._send(204, b"", "image/x-icon")
            if p == "/api/health":
                return self._json(200, {
                    "ok": True,
                    "ver": VER,
                    "board": len(self.app_ctx.reg.online()),
                    "time": now_str(),
                })
            if p == "/api/session":
                return self._json(200, {"authed": self._authed()})
            if not self._authed():
                return self._json(401, {"error": "请先登录"})
            if p == "/api/state":
                try:
                    limit = int((qs.get("limit") or ["50"])[0])
                except ValueError:
                    limit = 50
                limit = max(1, min(limit, 200))
                return self._json(200, {
                    "ver": VER,
                    "time": now_str(),
                    "online": len(self.app_ctx.reg.online()),
                    "board": self.app_ctx.reg.snapshot(),
                    "events": self.app_ctx.store.events(limit),
                    "stats": self.app_ctx.store.stats(),
                    "cards": self.app_ctx.store.cards(),
                })
            if p == "/api/events":
                try:
                    limit = int((qs.get("limit") or ["100"])[0])
                except ValueError:
                    limit = 100
                limit = max(1, min(limit, 500))
                kind = (qs.get("kind") or [""])[0]
                if kind not in ALLOWED_EVENT_KINDS:
                    kind = ""
                return self._json(200, {"events": self.app_ctx.store.events(limit, kind)})
            return self._json(404, {"error": "not found"})

        def do_POST(self):
            if not self._origin_ok():
                return self._json(403, {"error": "跨站请求已被拒绝"})
            p = self._path()
            body = self._body()
            ip = self._client_ip()

            if p == "/api/login":
                return self._login(body, ip)
            if p == "/api/logout":
                self.app_ctx.auth.drop(self._cookie("dc_sid"))
                return self._json(
                    200,
                    {"ok": True},
                    extra={"Set-Cookie": self._cookie_header("", 0)},
                )
            if not self._authed():
                return self._json(401, {"error": "请先登录"})
            if p == "/api/open":
                n = self.app_ctx.gw.open_door("web", ip)
                if n == 0:
                    return self._json(
                        409, {"error": "门禁板当前不在线, 指令未能下发", "sent": 0}
                    )
                return self._json(200, {"ok": True, "sent": n, "time": now_str()})
            if p == "/api/cards/update":
                uid = str(body.get("uid") or "").strip().upper()
                if not uid:
                    return self._json(400, {"error": "缺少 uid"})
                label = body.get("label")
                enabled = body.get("enabled")
                self.app_ctx.store.card_update(
                    uid,
                    label=None if label is None else str(label)[:40],
                    enabled=None if enabled is None else bool(enabled),
                )
                return self._json(200, {"ok": True})
            if p == "/api/cards/delete":
                uid = str(body.get("uid") or "").strip().upper()
                if not uid:
                    return self._json(400, {"error": "缺少 uid"})
                self.app_ctx.store.card_delete(uid)
                self.app_ctx.store.add_event(
                    "admin", "INFO", detail="card deleted %s" % uid, ip=ip
                )
                return self._json(200, {"ok": True})
            if p == "/api/password":
                old = str(body.get("old") or "")
                new = str(body.get("new") or "")
                if not self.app_ctx.auth.verify(old):
                    return self._json(400, {"error": "原密码不正确"})
                if len(new) < 6:
                    return self._json(400, {"error": "新密码至少 6 位"})
                self.app_ctx.auth.set_password(new)
                self.app_ctx.store.add_event(
                    "admin", "INFO", detail="web password changed", ip=ip
                )
                return self._json(200, {"ok": True, "relogin": True})
            return self._json(404, {"error": "not found"})

        def _login(self, body, ip):
            left = self.app_ctx.auth.throttled(ip)
            if left:
                return self._json(429, {"error": "尝试过多, 请 %d 秒后再试" % left})
            pwd = str(body.get("password") or "")
            if not pwd:
                return self._json(400, {"error": "请输入后台密码"})
            if not self.app_ctx.auth.verify(pwd):
                self.app_ctx.auth.fail(ip)
                self.app_ctx.store.add_event("admin", "DENY", detail="login failed", ip=ip)
                return self._json(401, {"error": "密码不正确"})
            self.app_ctx.auth.clear_fails(ip)
            tok = self.app_ctx.auth.new_session()
            self.app_ctx.store.add_event("admin", "OK", detail="login ok", ip=ip)
            return self._json(
                200,
                {"ok": True},
                extra={"Set-Cookie": self._cookie_header(tok, SESSION_TTL)},
            )

    return Handler
