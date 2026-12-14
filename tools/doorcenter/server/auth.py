# -*- coding: utf-8 -*-
"""后台密码凭据、会话管理与登录防爆破限流."""

import hashlib
import hmac
import json
import os
import threading
import time

from .config import (
    LOGIN_LOCK_SEC,
    LOGIN_MAX_FAIL,
    MAX_FAIL_RECORDS,
    MAX_SESSIONS,
    SESSION_TTL,
    now_str,
)


class Auth:
    """后台密码与登录会话.

    密码不存数据库, 而是独立凭据文件 (默认与数据库同目录的 doorcenter-auth.json),
    清库、换库或重新部署都不会重置密码; 文件中仅保存 PBKDF2 摘要与随机盐.
    """

    def __init__(self, auth_file):
        self.path = auth_file
        self.lock = threading.Lock()
        self.sessions = {}
        self.fails = {}
        d = os.path.dirname(os.path.abspath(auth_file))
        if d and not os.path.isdir(d):
            os.makedirs(d, exist_ok=True)
        self.data = self._load()

    def _load(self):
        try:
            with open(self.path, "r", encoding="utf-8") as f:
                obj = json.load(f)
            if isinstance(obj, dict) and obj.get("pwd_salt") and obj.get("pwd_hash"):
                return obj
        except (OSError, ValueError):
            pass
        return {}

    def exists(self):
        with self.lock:
            return bool(self.data)

    def _save(self, payload):
        tmp = self.path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(payload, f, ensure_ascii=False, indent=2)
        try:
            os.chmod(tmp, 0o600)
        except OSError:
            pass
        os.replace(tmp, self.path)

    @staticmethod
    def _hash(pwd, salt_hex):
        return hashlib.pbkdf2_hmac(
            "sha256", pwd.encode("utf-8"), bytes.fromhex(salt_hex), 200000
        ).hex()

    def _prune_sessions_locked(self, now):
        expired = [k for k, exp in self.sessions.items() if exp < now]
        for k in expired:
            self.sessions.pop(k, None)
        while len(self.sessions) >= MAX_SESSIONS:
            oldest = min(self.sessions, key=self.sessions.get)
            self.sessions.pop(oldest, None)

    def _prune_fails_locked(self, now):
        stale = [
            ip for ip, (cnt, until) in self.fails.items()
            if (until > 0.0 and until < now) or (cnt == 0 and until == 0.0)
        ]
        for ip in stale:
            self.fails.pop(ip, None)
        if len(self.fails) >= MAX_FAIL_RECORDS:
            for ip in list(self.fails.keys())[: len(self.fails) - MAX_FAIL_RECORDS + 1]:
                self.fails.pop(ip, None)

    def set_password(self, pwd):
        salt = os.urandom(16).hex()
        payload = {
            "pwd_salt": salt,
            "pwd_hash": self._hash(pwd, salt),
            "updated": now_str(),
        }
        with self.lock:
            self._save(payload)
            self.data = payload
            self.sessions.clear()

    def verify(self, pwd):
        with self.lock:
            salt = self.data.get("pwd_salt")
            expect = self.data.get("pwd_hash")
        if not salt or not expect:
            return False
        return hmac.compare_digest(self._hash(pwd, salt), expect)

    def new_session(self):
        tok = os.urandom(24).hex()
        now = time.time()
        with self.lock:
            self._prune_sessions_locked(now)
            self.sessions[tok] = now + SESSION_TTL
        return tok

    def check(self, tok):
        if not tok:
            return False
        now = time.time()
        with self.lock:
            exp = self.sessions.get(tok)
            if not exp:
                return False
            if exp < now:
                self.sessions.pop(tok, None)
                return False
            return True

    def drop(self, tok):
        with self.lock:
            self.sessions.pop(tok, None)

    def throttled(self, ip):
        now = time.time()
        with self.lock:
            rec = self.fails.get(ip)
            if not rec:
                return 0
            left = rec[1] - now
            if left > 0:
                return int(left)
            if rec[1] > 0.0:
                self.fails.pop(ip, None)
            return 0

    def fail(self, ip):
        now = time.time()
        with self.lock:
            self._prune_fails_locked(now)
            fails, until = self.fails.get(ip, (0, 0.0))
            if until > 0.0 and until < now:
                fails = 0
            fails += 1
            until = (now + LOGIN_LOCK_SEC) if fails >= LOGIN_MAX_FAIL else 0.0
            self.fails[ip] = (fails, until)

    def clear_fails(self, ip):
        with self.lock:
            self.fails.pop(ip, None)
