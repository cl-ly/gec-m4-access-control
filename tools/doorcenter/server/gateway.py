# -*- coding: utf-8 -*-
"""门禁板 TCP 长连接注册表、协议网关与接入服务."""

import hmac
import socket
import threading
import time

from .config import (
    ALLOWED_CARD_RESULTS,
    ALLOWED_PWD_RESULTS,
    IDLE_REAP_SEC,
    LOOPBACK_IPS,
    MAX_BOARD_CONNS,
    MAX_UID_LEN,
    MIN_UID_LEN,
    ONLINE_WINDOW,
    OPEN_ACK_WAIT,
    OPEN_TARGET_AGE,
    VER,
    now_str,
    stamp,
)


def _valid_uid(uid):
    return (
        MIN_UID_LEN <= len(uid) <= MAX_UID_LEN
        and all(ch in "0123456789ABCDEF" for ch in uid)
    )


class BoardConn:
    """单条门禁板 TCP 连接, 带独立发送锁防止收发线程并发写帧交错."""

    def __init__(self, sock, addr):
        self.sock = sock
        self.addr = addr
        self.since = now_str()
        self.last_seen = time.time()
        self._send_lock = threading.Lock()

    def send(self, payload):
        with self._send_lock:
            self.sock.sendall(payload)


class Registry:
    """线程安全的板子连接表."""

    def __init__(self, max_conns=MAX_BOARD_CONNS):
        self.lock = threading.Lock()
        self.items = []
        self.pending = set()
        self.max_conns = int(max_conns)

    def add(self, sock, addr):
        c = BoardConn(sock, addr)
        with self.lock:
            if len(self.items) >= self.max_conns:
                return None
            self.items.append(c)
        return c

    def drop(self, c):
        with self.lock:
            if c in self.items:
                self.items.remove(c)
            self.pending.discard(c)
        try:
            c.sock.close()
        except OSError:
            pass

    def touch(self, c):
        c.last_seen = time.time()

    def online(self):
        now = time.time()
        with self.lock:
            return [c for c in self.items if (now - c.last_seen) <= ONLINE_WINDOW]

    def snapshot(self):
        now = time.time()
        with self.lock:
            items = list(self.items)
        out = []
        for c in items:
            age = int(now - c.last_seen)
            out.append({
                "peer": "%s:%d" % (c.addr[0], c.addr[1]),
                "since": c.since,
                "age": age,
                "online": age <= ONLINE_WINDOW,
            })
        return out

    def push(self, payload, max_age=None):
        n = 0
        dead = []
        now = time.time()
        for c in self.online():
            if (max_age is not None) and ((now - c.last_seen) > max_age):
                continue
            try:
                c.send(payload)
                n += 1
                stamp("sent %r to board %s:%d" % (payload, c.addr[0], c.addr[1]))
            except OSError:
                dead.append(c)
        for c in dead:
            self.drop(c)
        return n

    def queue_open(self, max_age=OPEN_TARGET_AGE):
        """把 OPEN 记在活跃连接上, 等它下一次 PING 时随 PONG 一起下发."""
        now = time.time()
        with self.lock:
            items = [c for c in self.items if (now - c.last_seen) <= max_age]
            for c in items:
                self.pending.add(c)
            return len(items)

    def take_pending(self, c):
        with self.lock:
            if c in self.pending:
                self.pending.remove(c)
                return True
            return False

    def clear_pending(self):
        with self.lock:
            self.pending.clear()


class Gateway:
    """板子协议解析与双路径远程开门调度.

    默认仅允许本机回环 (127.0.0.1 / ::1) 通过 8080 端口发送管理指令 (OPEN / STATUS),
    防止公网暴露的板子接入端口被未鉴权客户端直接开门.
    """

    def __init__(self, store, reg, verbose=False,
                 allow_remote_tcp_open=False, tcp_cmd_token=""):
        self.store = store
        self.reg = reg
        self.lock = threading.Lock()
        self._open_lock = threading.Lock()
        self.last_open = 0.0
        self.verbose = bool(verbose)
        self.allow_remote_tcp_open = bool(allow_remote_tcp_open)
        self.tcp_cmd_token = str(tcp_cmd_token or "")
        self.ack_evt = threading.Event()

    def _tcp_cmd_allowed(self, ip, token=""):
        if ip in LOOPBACK_IPS:
            return True
        if self.allow_remote_tcp_open:
            return True
        if self.tcp_cmd_token and token:
            return hmac.compare_digest(token, self.tcp_cmd_token)
        return False

    def status_text(self):
        lines = ["STATUS", "ver=%s" % VER, "board=%d" % len(self.reg.online())]
        for p in self.reg.snapshot():
            lines.append("peer %s since %s age=%ds %s" % (
                p["peer"], p["since"], p["age"], "ONLINE" if p["online"] else "STALE"
            ))
        return "\n".join(lines) + "\n"

    def open_door(self, source, ip=""):
        with self._open_lock:
            self.ack_evt.clear()
            # 双路径投递: 立即下发一次 + 活跃连接记待补发, 下次 PING 时随 PONG\nOPEN\n 捎带
            queued = self.reg.queue_open()
            n = self.reg.push(b"OPEN\n", max_age=OPEN_TARGET_AGE)
            with self.lock:
                self.last_open = time.time() if (n or queued) else 0.0
            got = self.ack_evt.wait(OPEN_ACK_WAIT) if (n or queued) else False
            self.store.add_event(
                "remote",
                "SENT" if (n or queued) else "FAIL",
                detail="source=%s immediate=%d queued=%d ack=%s"
                       % (source, n, queued, "yes" if got else "pending"),
                ip=ip,
            )
            stamp("remote open by %s -> immediate %d, queued %d, ack %s"
                  % (source, n, queued, "yes" if got else "pending"))
            return max(n, queued)

    def handle(self, conn, raw):
        line = raw.decode("ascii", "replace").strip()
        if not line:
            return
        fields = line.split(None, 1)
        cmd = fields[0].upper()
        arg_token = fields[1].strip() if len(fields) > 1 else ""
        up = line.upper()
        ip = conn.addr[0]
        if self.verbose:
            stamp("board line %s <- %r" % (ip, line[:80]))

        if up == "PING":
            if self.reg.take_pending(conn):
                self._send(conn, b"PONG\nOPEN\n")
                stamp("queued OPEN delivered with PONG to %s" % ip)
            else:
                self._send(conn, b"PONG\n")
            return

        if cmd == "STATUS":
            if not self._tcp_cmd_allowed(ip, arg_token):
                self._send(conn, b"DENY\n")
                self.store.add_event("system", "DENY", detail="unauthorized tcp STATUS", ip=ip)
                return
            self._send(conn, self.status_text().encode("ascii", "replace"))
            return

        if cmd in ("OPEN", "OPENNOW"):
            if not self._tcp_cmd_allowed(ip, arg_token):
                self._send(conn, b"DENY\n")
                self.store.add_event("system", "DENY", detail="unauthorized tcp OPEN", ip=ip)
                stamp("rejected unauthorized tcp OPEN from %s" % ip)
                return
            n = self.open_door("tcp", ip)
            self._send(conn, ("SENT %d\n" % n).encode("ascii"))
            return

        if up.startswith("CARD"):
            parts = line.split(",")
            uid = parts[1].strip().upper() if len(parts) > 1 else ""
            res = parts[2].strip().upper() if len(parts) > 2 else "?"
            if res not in ALLOWED_CARD_RESULTS:
                res = "?"
            if _valid_uid(uid):
                self.store.card_seen(uid)
            else:
                uid = uid[:MAX_UID_LEN]
            self.store.add_event("card", res, uid=uid, detail="uid=%s" % uid, ip=ip)
            stamp("card %s %s" % (uid or "?", res))
            return

        if up.startswith("PWD"):
            parts = line.split(",")
            res = parts[1].strip().upper() if len(parts) > 1 else "?"
            if res not in ALLOWED_PWD_RESULTS:
                res = "?"
            self.store.add_event("password", res, detail="password auth", ip=ip)
            stamp("password %s" % res)
            return

        if up == "OK":
            self.ack_evt.set()
            self.reg.clear_pending()
            latency = 0
            with self.lock:
                if self.last_open:
                    latency = int((time.time() - self.last_open) * 1000)
                    self.last_open = 0.0
            self.store.add_event(
                "remote", "OK", detail="board confirmed open", ip=ip, latency_ms=latency
            )
            stamp("board confirmed open (%d ms)" % latency)
            return

        self.store.add_event("system", "INFO", detail=line[:120], ip=ip)

    @staticmethod
    def _send(conn, payload):
        try:
            conn.send(payload)
        except OSError:
            pass


class BoardServer(threading.Thread):
    """板子 TCP 接入服务, 负责连接上限保护与静默僵尸连接回收."""

    daemon = True

    def __init__(self, host, port, gw, reg, idle_reap_sec=IDLE_REAP_SEC):
        threading.Thread.__init__(self, daemon=True)
        self.host = host
        self.port = port
        self.gw = gw
        self.reg = reg
        self.idle_reap_sec = float(idle_reap_sec)
        self._stop = threading.Event()
        self._sock = None

    def stop(self):
        self._stop.set()
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass

    def run(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind((self.host, self.port))
        s.listen(16)
        s.settimeout(1.0)
        self._sock = s
        stamp("board gateway listening on %s:%d" % (self.host, self.port))
        while not self._stop.is_set():
            try:
                c, a = s.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            try:
                c.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
            except OSError:
                pass
            threading.Thread(target=self._serve, args=(c, a), daemon=True).start()

    def _serve(self, c, a):
        conn = self.reg.add(c, a)
        if conn is None:
            stamp("board connection rejected (limit reached) from %s:%d" % (a[0], a[1]))
            try:
                c.close()
            except OSError:
                pass
            return

        stamp("board connected from %s:%d" % (a[0], a[1]))
        self.gw.store.add_event("system", "INFO", detail="board connected", ip=a[0])
        c.settimeout(1.0)
        buf = b""
        try:
            while not self._stop.is_set():
                try:
                    d = c.recv(512)
                except socket.timeout:
                    if (time.time() - conn.last_seen) > self.idle_reap_sec:
                        stamp("reaping idle board connection %s:%d" % (a[0], a[1]))
                        break
                    continue
                except OSError:
                    break
                if not d:
                    break
                self.reg.touch(conn)
                buf += d
                while b"\n" in buf:
                    line, buf = buf.split(b"\n", 1)
                    self.gw.handle(conn, line)
                if len(buf) > 2048:
                    buf = b""
        finally:
            self.reg.drop(conn)
            self.gw.store.add_event("system", "INFO", detail="board disconnected", ip=a[0])
            stamp("board disconnected %s:%d" % (a[0], a[1]))
