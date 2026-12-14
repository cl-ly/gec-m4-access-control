# -*- coding: utf-8 -*-
"""SQLite 持久化存储层."""

import os
import sqlite3
import threading
import time

from .config import now_dt, now_str

SCHEMA = """
CREATE TABLE IF NOT EXISTS events (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  ts TEXT NOT NULL,
  epoch REAL NOT NULL,
  kind TEXT NOT NULL,
  result TEXT NOT NULL,
  uid TEXT NOT NULL DEFAULT '',
  detail TEXT NOT NULL DEFAULT '',
  ip TEXT NOT NULL DEFAULT '',
  latency_ms INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS idx_events_epoch ON events(epoch DESC);
CREATE TABLE IF NOT EXISTS cards (
  uid TEXT PRIMARY KEY,
  label TEXT NOT NULL DEFAULT '',
  enabled INTEGER NOT NULL DEFAULT 1,
  added_at TEXT NOT NULL DEFAULT '',
  last_seen TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS settings (
  k TEXT PRIMARY KEY,
  v TEXT NOT NULL
);
"""


class Store:
    """SQLite 落库, 短连接 + 互斥锁串行化读写."""

    def __init__(self, path):
        self.path = path
        d = os.path.dirname(os.path.abspath(path))
        if d and not os.path.isdir(d):
            os.makedirs(d, exist_ok=True)
        self.lock = threading.Lock()
        c = self._conn()
        try:
            c.executescript(SCHEMA)
            c.commit()
        finally:
            c.close()

    def _conn(self):
        c = sqlite3.connect(self.path, timeout=15)
        c.row_factory = sqlite3.Row
        c.execute("PRAGMA journal_mode=WAL")
        c.execute("PRAGMA synchronous=NORMAL")
        return c

    def add_event(self, kind, result, uid="", detail="", ip="", latency_ms=0):
        ts = now_str()
        ep = time.time()
        with self.lock:
            c = self._conn()
            try:
                cur = c.execute(
                    "INSERT INTO events(ts,epoch,kind,result,uid,detail,ip,latency_ms)"
                    " VALUES(?,?,?,?,?,?,?,?)",
                    (ts, ep, kind, result, uid, detail, ip, int(latency_ms)),
                )
                c.commit()
                return cur.lastrowid
            finally:
                c.close()

    def events(self, limit=50, kind=""):
        q = "SELECT * FROM events"
        args = []
        if kind:
            q += " WHERE kind=?"
            args.append(kind)
        q += " ORDER BY id DESC LIMIT ?"
        args.append(int(limit))
        with self.lock:
            c = self._conn()
            try:
                rows = c.execute(q, args).fetchall()
            finally:
                c.close()
        return [dict(r) for r in rows]

    def stats(self):
        """单次聚合查询当日分类统计 + 总事件数, 避免多次扫表."""
        day0 = now_dt().replace(hour=0, minute=0, second=0, microsecond=0).timestamp()
        out = {
            "today_card_ok": 0,
            "today_card_deny": 0,
            "today_pwd_ok": 0,
            "today_pwd_deny": 0,
            "today_pwd_lock": 0,
            "today_remote": 0,
            "total_events": 0,
        }
        with self.lock:
            c = self._conn()
            try:
                rows = c.execute(
                    "SELECT kind, result, COUNT(*) AS cnt FROM events"
                    " WHERE epoch>=? GROUP BY kind, result",
                    (day0,),
                ).fetchall()
                tot = c.execute("SELECT COUNT(*) FROM events").fetchone()
            finally:
                c.close()

        for r in rows:
            k = r["kind"]
            res = r["result"]
            cnt = int(r["cnt"])
            if k == "card":
                if res == "OK":
                    out["today_card_ok"] += cnt
                else:
                    out["today_card_deny"] += cnt
            elif k == "password":
                if res == "OK":
                    out["today_pwd_ok"] += cnt
                elif res == "DENY":
                    out["today_pwd_deny"] += cnt
                elif res == "LOCK":
                    out["today_pwd_lock"] += cnt
            elif k == "remote" and res == "OK":
                out["today_remote"] += cnt

        out["total_events"] = int(tot[0]) if tot and tot[0] is not None else 0
        return out

    def cards(self):
        with self.lock:
            c = self._conn()
            try:
                rows = c.execute(
                    "SELECT * FROM cards ORDER BY last_seen DESC, uid ASC"
                ).fetchall()
            finally:
                c.close()
        return [dict(r) for r in rows]

    def card_seen(self, uid):
        ts = now_str()
        with self.lock:
            c = self._conn()
            try:
                c.execute(
                    "INSERT INTO cards(uid,label,enabled,added_at,last_seen) VALUES(?,?,?,?,?)"
                    " ON CONFLICT(uid) DO UPDATE SET last_seen=excluded.last_seen",
                    (uid, "", 1, ts, ts),
                )
                c.commit()
            finally:
                c.close()

    def card_update(self, uid, label=None, enabled=None):
        with self.lock:
            c = self._conn()
            try:
                if label is not None:
                    c.execute("UPDATE cards SET label=? WHERE uid=?", (label, uid))
                if enabled is not None:
                    c.execute(
                        "UPDATE cards SET enabled=? WHERE uid=?",
                        (1 if enabled else 0, uid),
                    )
                c.commit()
            finally:
                c.close()

    def card_delete(self, uid):
        with self.lock:
            c = self._conn()
            try:
                c.execute("DELETE FROM cards WHERE uid=?", (uid,))
                c.commit()
            finally:
                c.close()

    def get_setting(self, k, default=""):
        with self.lock:
            c = self._conn()
            try:
                r = c.execute("SELECT v FROM settings WHERE k=?", (k,)).fetchone()
            finally:
                c.close()
        return r["v"] if r else default

    def set_setting(self, k, v):
        with self.lock:
            c = self._conn()
            try:
                c.execute(
                    "INSERT INTO settings(k,v) VALUES(?,?)"
                    " ON CONFLICT(k) DO UPDATE SET v=excluded.v",
                    (k, v),
                )
                c.commit()
            finally:
                c.close()
