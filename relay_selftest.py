#!/usr/bin/env python3
"""End-to-end tests for the TetherVPN relay (relay.c).

Starts a fake upstream proxy (the phone) and the relay built from relay.c, then
checks the things the relay exists for: plain HTTP forwarding with the absolute
URI, CONNECT tunnelling, many connections at once, big bodies streamed rather
than buffered, a dead upstream reported as 502, the upstream address changing
while the relay runs, and the port being free again after a stop.

    python3 relay_selftest.py ./build/relay_selftest

Only needs the Python standard library.
"""
import os
import socket
import subprocess
import sys
import threading
import time

FAILS = []


def check(name, ok, detail=""):
    print(("PASS  " if ok else "FAIL  ") + name + (("  " + detail) if (detail and not ok) else ""))
    if not ok:
        FAILS.append(name)


class FakeProxy(object):
    """A stand-in for the proxy the phone serves."""

    def __init__(self, name):
        self.name = name
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.sock.listen(64)
        self.seen = []
        self.headers = []
        self.lock = threading.Lock()
        self.stop = False
        threading.Thread(target=self._accept, daemon=True).start()

    def _accept(self):
        while not self.stop:
            try:
                c, _ = self.sock.accept()
            except OSError:
                return
            threading.Thread(target=self._handle, args=(c,), daemon=True).start()

    def _handle(self, c):
        try:
            buf = b""
            while b"\r\n\r\n" not in buf:
                d = c.recv(65536)
                if not d:
                    return
                buf += d
            head, rest = buf.split(b"\r\n\r\n", 1)
            lines = head.decode("latin-1").split("\r\n")
            with self.lock:
                self.seen.append(lines[0])
                self.headers.append(lines[1:])
            if lines[0].upper().startswith("CONNECT"):
                c.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")
                if rest:
                    c.sendall(rest)
                while True:
                    d = c.recv(65536)
                    if not d:
                        break
                    c.sendall(d)
            else:
                body = (self.name + " saw: " + lines[0] + "\n").encode()
                c.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
                          b"Content-Length: %d\r\nConnection: close\r\n\r\n" % len(body) + body)
        except OSError:
            pass
        finally:
            try:
                c.close()
            except OSError:
                pass

    def close(self):
        self.stop = True
        try:
            self.sock.close()
        except OSError:
            pass


class Relay(object):
    def __init__(self, exe, listen_port, up):
        self.port = listen_port
        self.p = subprocess.Popen(
            [exe, str(listen_port), "127.0.0.1", str(up.port)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, bufsize=1)
        line = self.p.stdout.readline().strip()
        if not line.startswith("READY"):
            raise RuntimeError("relay did not start: " + line)

    def cmd(self, text):
        self.p.stdin.write(text + "\n")
        self.p.stdin.flush()
        return self.p.stdout.readline().strip()

    def quit(self):
        try:
            self.cmd("quit")
            self.p.wait(timeout=10)
        except Exception:
            self.p.kill()


def recv_all(s, limit=1 << 20):
    data = b""
    while len(data) < limit:
        d = s.recv(65536)
        if not d:
            break
        data += d
        if b"Content-Length: " in data:
            head, _, body = data.partition(b"\r\n\r\n")
            for line in head.split(b"\r\n"):
                if line.lower().startswith(b"content-length:"):
                    if len(body) >= int(line.split(b":")[1]):
                        return data
    return data


def get_free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def port_is_free(port):
    """Nothing is listening any more: nothing accepts, and the port can be
    taken again (TIME_WAIT from the last connections is allowed, a live
    listener is not)."""
    c = socket.socket()
    try:
        if c.connect_ex(("127.0.0.1", port)) == 0:
            return False
    finally:
        c.close()
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    try:
        s.bind(("127.0.0.1", port))
        s.listen(1)
        return True
    except OSError:
        return False
    finally:
        s.close()


def main():
    exe = sys.argv[1] if len(sys.argv) > 1 else "./build/relay_selftest"
    if not os.path.exists(exe):
        print("relay_selftest binary not found at " + exe)
        return 2

    phone = FakeProxy("phone")
    relay_port = get_free_port()
    relay = Relay(exe, relay_port, phone)

    # 1. plain HTTP is forwarded with the absolute URI
    c = socket.create_connection(("127.0.0.1", relay_port), timeout=10)
    c.sendall(b"GET http://example.test/hello?x=1 HTTP/1.1\r\n"
              b"Host: example.test\r\n"
              b"User-Agent: relaytest\r\n"
              b"Proxy-Connection: keep-alive\r\n\r\n")
    resp = recv_all(c)
    c.close()
    check("plain HTTP answered", b"200 OK" in resp and b"phone saw: GET http://example.test/hello?x=1 HTTP/1.1" in resp, resp[:200].decode("latin-1", "replace"))
    hdrs = [h.lower() for h in phone.headers[-1]] if phone.headers else []
    check("plain HTTP: no Proxy-Connection forwarded", not any(h.startswith("proxy-connection") for h in hdrs), str(hdrs))
    check("plain HTTP: upstream told Connection: close", any(h.strip() == "connection: close" for h in hdrs), str(hdrs))
    check("plain HTTP: other headers kept", any(h.startswith("user-agent: relaytest") for h in hdrs), str(hdrs))

    # 2. origin-form request gets an absolute URI built from Host
    c = socket.create_connection(("127.0.0.1", relay_port), timeout=10)
    c.sendall(b"GET /origin HTTP/1.1\r\nHost: origin.test\r\n\r\n")
    resp = recv_all(c)
    c.close()
    check("origin-form request rewritten", b"phone saw: GET http://origin.test/origin HTTP/1.1" in resp, resp[:200].decode("latin-1", "replace"))

    # 3. CONNECT tunnel carries bytes both ways
    c = socket.create_connection(("127.0.0.1", relay_port), timeout=10)
    c.sendall(b"CONNECT example.test:443 HTTP/1.1\r\nHost: example.test:443\r\n\r\n")
    head = b""
    while b"\r\n\r\n" not in head:
        d = c.recv(4096)
        if not d:
            break
        head += d
    check("CONNECT accepted", b"200 Connection established" in head, head[:120].decode("latin-1", "replace"))
    c.sendall(b"ping-through-the-tunnel")
    got = b""
    while len(got) < 21:
        d = c.recv(4096)
        if not d:
            break
        got += d
    c.close()
    check("CONNECT tunnels bytes both ways", got == b"ping-through-the-tunnel", repr(got))
    check("CONNECT forwarded upstream", any(s.upper().startswith("CONNECT EXAMPLE.TEST:443") for s in phone.seen), str(phone.seen))

    # 4. a big body streams through without being buffered whole
    c = socket.create_connection(("127.0.0.1", relay_port), timeout=20)
    c.sendall(b"CONNECT big.test:443 HTTP/1.1\r\nHost: big.test:443\r\n\r\n")
    head = b""
    while b"\r\n\r\n" not in head:
        head += c.recv(4096)
    payload = bytes((i * 7) % 251 for i in range(4 * 1024 * 1024))
    out = []

    def sender():
        c.sendall(payload)
    t = threading.Thread(target=sender, daemon=True)
    t.start()
    got = b""
    while len(got) < len(payload):
        d = c.recv(262144)
        if not d:
            break
        got += d
    t.join(timeout=20)
    c.close()
    check("4 MB streamed through a tunnel intact", got == payload, "got %d of %d bytes" % (len(got), len(payload)))

    # 5. many connections at once
    results = {}

    def worker(i):
        try:
            s = socket.create_connection(("127.0.0.1", relay_port), timeout=15)
            s.sendall(b"CONNECT many.test:443 HTTP/1.1\r\nHost: many.test:443\r\n\r\n")
            head = b""
            while b"\r\n\r\n" not in head:
                head += s.recv(4096)
            if b"200" not in head:
                results[i] = False
                return
            msg = ("payload-%03d-" % i).encode() * 50
            s.sendall(msg)
            got = b""
            while len(got) < len(msg):
                d = s.recv(65536)
                if not d:
                    break
                got += d
            results[i] = (got == msg)
            s.close()
        except OSError:
            results[i] = False

    threads = [threading.Thread(target=worker, args=(i,)) for i in range(30)]
    for t in threads:
        t.start()
    for t in threads:
        t.join(timeout=30)
    check("30 simultaneous tunnels all worked", len(results) == 30 and all(results.values()),
          str({k: v for k, v in results.items() if not v}))

    # 6. no upstream available is reported, not hung on
    relay.cmd("noup")
    c = socket.create_connection(("127.0.0.1", relay_port), timeout=10)
    c.sendall(b"GET http://example.test/ HTTP/1.1\r\nHost: example.test\r\n\r\n")
    resp = recv_all(c)
    c.close()
    check("missing upstream answered with 502", b"502" in resp, resp[:120].decode("latin-1", "replace"))
    relay.cmd("up")

    # 7. the upstream can change while the relay runs (phone comes back elsewhere)
    phone2 = FakeProxy("phone2")
    check("upstream switched", relay.cmd("host 127.0.0.1 %d" % phone2.port).startswith("OK"), "")
    c = socket.create_connection(("127.0.0.1", relay_port), timeout=10)
    c.sendall(b"GET http://second.test/ HTTP/1.1\r\nHost: second.test\r\n\r\n")
    resp = recv_all(c)
    c.close()
    check("new upstream used without a restart", b"phone2 saw:" in resp, resp[:200].decode("latin-1", "replace"))
    phone2.close()

    # 8. stop frees the port, and it can be started again on the same port
    check("stop acknowledged", relay.cmd("stop").startswith("STOPPED"), "")
    time.sleep(0.2)
    check("port free after stop", port_is_free(relay_port), "port %d still bound" % relay_port)
    check("restart on the same port", relay.cmd("start %d" % relay_port).startswith("READY"), "")
    relay.quit()
    check("port free after exit", port_is_free(relay_port), "port %d still bound" % relay_port)

    phone.close()
    print("")
    if FAILS:
        print("%d test(s) failed: %s" % (len(FAILS), ", ".join(FAILS)))
        return 1
    print("all relay tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
