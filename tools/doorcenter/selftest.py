#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""doorcenter 全链路自测脚本.

在随机空闲端口拉起服务进程, 用假板子 TCP 客户端模拟 ESP8266 通信,
并按 Web 后台方式调用 HTTP API, 核对事件落库、安全防护与重启持久化.

运行:  python3 selftest.py
"""

import json
import os
import shutil
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

from server.gateway import BoardConn, Gateway, Registry  # noqa: E402
from server.storage import Store  # noqa: E402

PY = sys.executable
PWD = "selftest-123456"

fails = []


def check(name, cond, extra=""):
    print(("PASS " if cond else "FAIL ") + name + ((" | " + str(extra)) if extra and not cond else ""))
    if not cond:
        fails.append(name)
    return cond


def pick_free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def wait_port(port, timeout=12.0, host="127.0.0.1"):
    end = time.time() + timeout
    while time.time() < end:
        try:
            s = socket.create_connection((host, port), timeout=0.5)
            s.close()
            return True
        except OSError:
            time.sleep(0.15)
    return False


def http_req(http_port, method, path, body=None, sid=None, extra_headers=None):
    url = "http://127.0.0.1:%d%s" % (http_port, path)
    data = None
    headers = dict(extra_headers or {})
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    if sid:
        headers["Cookie"] = "dc_sid=" + sid
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=8) as r:
            raw = r.read().decode("utf-8", "replace")
            ctype = r.headers.get("Content-Type", "") or ""
            if "application/json" in ctype:
                obj = json.loads(raw) if raw else {}
            else:
                obj = {"_raw": raw}
            return r.status, obj, r.headers
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            obj = json.loads(raw) if raw else {}
        except ValueError:
            obj = {"error": raw}
        return e.code, obj, e.headers


class Board:
    """假 ESP8266 客户端: 使用与固件一致的逐行 TCP 协议."""

    def __init__(self, board_port):
        self.sock = socket.create_connection(("127.0.0.1", board_port), timeout=5)
        self.sock.settimeout(6)
        self.buf = b""

    def send(self, text):
        self.sock.sendall(text.encode("ascii"))

    def read_line(self, timeout=6.0):
        end = time.time() + timeout
        while b"\n" not in self.buf:
            if time.time() > end:
                return ""
            try:
                d = self.sock.recv(512)
            except socket.timeout:
                return ""
            if not d:
                return ""
            self.buf += d
        line, self.buf = self.buf.split(b"\n", 1)
        return line.decode("ascii", "replace").strip()

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


def run_unit_checks(work_dir):
    """直接单元测试 Gateway 远程 TCP 权限门控与 Registry 防泄漏."""

    class FakeSock:
        def __init__(self):
            self.sent = []
            self.closed = False

        def sendall(self, data):
            self.sent.append(data)

        def close(self):
            self.closed = True

    db_unit = os.path.join(work_dir, "unit.db")
    store = Store(db_unit)
    reg = Registry(max_conns=2)
    gw = Gateway(store, reg, allow_remote_tcp_open=False, tcp_cmd_token="secret-tok")

    s_board = FakeSock()
    c_board = reg.add(s_board, ("192.0.2.10", 50001))
    s_ext = FakeSock()
    c_ext = reg.add(s_ext, ("198.51.100.7", 50002))
    s_over = FakeSock()
    check("registry enforces max_conns", reg.add(s_over, ("198.51.100.8", 50003)) is None)

    # 非回环无口令下发 OPEN 必须被拒绝
    gw.handle(c_ext, b"OPEN")
    check("external tcp OPEN rejected without token", s_ext.sent[-1] == b"DENY\n", s_ext.sent)

    # 非回环携带正确口令允许 STATUS
    gw.handle(c_ext, b"STATUS secret-tok")
    check("external tcp STATUS allowed with token", s_ext.sent[-1].startswith(b"STATUS\n"), s_ext.sent[-1:])

    # 双路径投递: 挂起 OPEN 后板子 PING 应收到 PONG\nOPEN\n
    reg.queue_open()
    check("pending contains active conn", c_board in reg.pending)
    gw.handle(c_board, b"PING")
    check("queued OPEN piggybacked on PONG", s_board.sent[-1] == b"PONG\nOPEN\n", s_board.sent)

    # Registry.drop() 必须同步清理 pending, 防止连接对象泄漏
    reg.queue_open()
    reg.drop(c_board)
    check("registry drop cleans pending set", c_board not in reg.pending)
    reg.drop(c_ext)


def main():
    # 使用当前目录下的工作临时目录, 规避受限令牌下 tempfile.mkdtemp 目录不可写问题
    tmp = os.path.join(HERE, ".selftest-tmp-%d" % os.getpid())
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp, exist_ok=True)

    run_unit_checks(tmp)

    board_port = pick_free_port()
    http_port = pick_free_port()
    db = os.path.join(tmp, "door.db")
    proc = subprocess.Popen(
        [
            PY,
            os.path.join(HERE, "doorcenter.py"),
            "--db", db,
            "--ui", os.path.join(HERE, "ui"),
            "--board-host", "127.0.0.1", "--board-port", str(board_port),
            "--http-host", "127.0.0.1", "--http-port", str(http_port),
            "--password", PWD,
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )

    try:
        if not wait_port(board_port) or not wait_port(http_port):
            proc.kill()
            out = proc.stdout.read().decode("utf-8", "replace")
            print("service did not start\n" + out)
            return 1

        # ---- 静态资源与未登录门控 ----
        st, _, _ = http_req(http_port, "GET", "/")
        check("index.html served", st == 200, st)
        st, _, _ = http_req(http_port, "GET", "/app.css")
        check("app.css served", st == 200, st)
        st, _, _ = http_req(http_port, "GET", "/app.js")
        check("app.js served", st == 200, st)
        st, body, _ = http_req(http_port, "GET", "/api/state")
        check("state requires login", st == 401, (st, body))
        st, body, _ = http_req(http_port, "GET", "/api/health")
        check("health public", st == 200 and body.get("ok") is True, (st, body))

        # ---- CSRF 跨站 Origin 防护 ----
        st, body, _ = http_req(
            http_port,
            "POST",
            "/api/login",
            {"password": PWD},
            extra_headers={"Origin": "https://evil.example"},
        )
        check("cross-origin POST rejected", st == 403, (st, body))

        # ---- 反代真实 IP 限流隔离 (A 爆破锁死不影响 B 正常登录) ----
        for _ in range(5):
            http_req(
                http_port,
                "POST",
                "/api/login",
                {"password": "wrong-one"},
                extra_headers={"X-Real-IP": "203.0.113.10"},
            )
        st, body, _ = http_req(
            http_port,
            "POST",
            "/api/login",
            {"password": PWD},
            extra_headers={"X-Real-IP": "203.0.113.10"},
        )
        check("throttled attacker ip locked", st == 429, (st, body))

        st, body, _ = http_req(
            http_port,
            "POST",
            "/api/login",
            {"password": "wrong-one"},
            extra_headers={"X-Real-IP": "203.0.113.20"},
        )
        check("bad login rejected", st == 401, (st, body))

        st, body, hdrs = http_req(
            http_port,
            "POST",
            "/api/login",
            {"password": PWD},
            extra_headers={"X-Real-IP": "203.0.113.20"},
        )
        setc = hdrs.get("Set-Cookie", "") or ""
        sid = ""
        for part in setc.split(";"):
            part = part.strip()
            if part.startswith("dc_sid="):
                sid = part[len("dc_sid="):]
        check("login ok with cookie (not locked by attacker ip)", st == 200 and sid != "", (st, setc))

        # ---- 板子侧协议 ----
        b = Board(board_port)
        b.send("PING\n")
        check("board gets PONG", b.read_line() == "PONG")

        b.send("CARD,9A8E7A0668,OK\n")
        b.send("CARD,DEADBEEF01,DENY\n")
        b.send("CARD," + ("A" * 64) + ",DENY\n")  # 超长伪造 UID 不得污染 cards 表
        b.send("PWD,OK\n")
        b.send("PWD,DENY\n")
        b.send("PWD,LOCK\n")
        time.sleep(0.8)

        st, body, _ = http_req(http_port, "GET", "/api/state", sid=sid)
        check("state readable when logged in", st == 200, (st, body))
        check("board counted online", body.get("online") == 1, body.get("online"))
        stats = body.get("stats") or {}
        check("card OK recorded", stats.get("today_card_ok") == 1, stats)
        check("card DENY recorded", stats.get("today_card_deny") == 2, stats)
        check("password OK recorded", stats.get("today_pwd_ok") == 1, stats)
        check("password DENY recorded", stats.get("today_pwd_deny") == 1, stats)
        check("password LOCK recorded", stats.get("today_pwd_lock") == 1, stats)
        uids = [c.get("uid") for c in (body.get("cards") or [])]
        check("card uid auto collected", "9A8E7A0668" in uids, uids)
        check("oversized uid excluded from cards", all(len(u) <= 32 for u in uids) and len(uids) == 2, uids)

        evs = body.get("events") or []
        card_ev = [e for e in evs if e.get("kind") == "card" and e.get("uid") == "9A8E7A0668"]
        check(
            "card event has timestamp",
            bool(card_ev) and len(card_ev[0].get("ts", "")) == 19,
            card_ev[:1],
        )

        # ---- 远程开门往返 ----
        st, body, _ = http_req(http_port, "POST", "/api/open", {}, sid=sid)
        check("open accepted", st == 200 and body.get("sent") == 1, (st, body))
        line = b.read_line()
        check("board received OPEN", line == "OPEN", line)
        b.send("OK\n")
        time.sleep(0.8)

        st, body, _ = http_req(http_port, "GET", "/api/events?limit=50", sid=sid)
        rem = [e for e in (body.get("events") or []) if e.get("kind") == "remote"]
        kinds = [(e.get("result"), e.get("latency_ms")) for e in rem]
        check("remote SENT logged", any(k[0] == "SENT" for k in kinds), kinds)
        check("remote OK logged with latency", any(k[0] == "OK" and k[1] >= 0 for k in kinds), kinds)

        # ---- 本机回环 TCP STATUS 仍兼容 ----
        ctl = Board(board_port)
        ctl.send("STATUS\n")
        check("loopback tcp STATUS allowed", ctl.read_line() == "STATUS")
        ctl.close()

        # ---- 离线拒开 ----
        b.close()
        time.sleep(1.2)
        st, body, _ = http_req(http_port, "POST", "/api/open", {}, sid=sid)
        check("open refused when board offline", st == 409, (st, body))

        # ---- 门卡备注与持久保存 ----
        st, body, _ = http_req(
            http_port,
            "POST",
            "/api/cards/update",
            {"uid": "9A8E7A0668", "label": "gate main", "enabled": True},
            sid=sid,
        )
        check("card label saved", st == 200, (st, body))
        st, body, _ = http_req(http_port, "GET", "/api/state", sid=sid)
        got = [c for c in (body.get("cards") or []) if c.get("uid") == "9A8E7A0668"]
        check("card label persisted", bool(got) and got[0].get("label") == "gate main", got[:1])

        # ---- 改密与旧会话失效 ----
        st, body, _ = http_req(
            http_port, "POST", "/api/password", {"old": "nope", "new": "abcdef123"}, sid=sid
        )
        check("password change needs old", st == 400, (st, body))
        st, body, _ = http_req(
            http_port, "POST", "/api/password", {"old": PWD, "new": "abcdef123"}, sid=sid
        )
        check("password changed", st == 200, (st, body))
        st, body, _ = http_req(http_port, "GET", "/api/state", sid=sid)
        check("old session dropped after change", st == 401, (st, body))
        st, body, _ = http_req(http_port, "POST", "/api/login", {"password": "abcdef123"})
        check("new password works", st == 200, (st, body))

        # ---- 重启保留自定义密码 ----
        proc.terminate()
        proc.wait(timeout=10)
        proc = subprocess.Popen(
            [
                PY,
                os.path.join(HERE, "doorcenter.py"),
                "--db", db,
                "--ui", os.path.join(HERE, "ui"),
                "--board-host", "127.0.0.1", "--board-port", str(board_port),
                "--http-host", "127.0.0.1", "--http-port", str(http_port),
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        if not wait_port(http_port):
            check("restart ok", False, "http not up")
        else:
            st, body, _ = http_req(http_port, "POST", "/api/login", {"password": "abcdef123"})
            check("password survives restart without --password", st == 200, (st, body))
            st, body, _ = http_req(http_port, "POST", "/api/login", {"password": PWD})
            check("initial password no longer works", st == 401, (st, body))

    finally:
        try:
            proc.terminate()
            proc.wait(timeout=10)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass
        shutil.rmtree(tmp, ignore_errors=True)

    print("")
    if fails:
        print("FAILED: %d check(s): %s" % (len(fails), ", ".join(fails)))
        return 1
    print("ALL CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
