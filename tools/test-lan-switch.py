#!/usr/bin/env python3
"""The switch (tools/strata-switch.c, doc/lan-proposal.md) driven by scripted
members, over UDP and WebSocket: hello and welcome, names and numbers, the
member list, packets between members, spoofed sources, broadcast, the
switch's DNS answers, its pings and refused connections, keep-alive, bye, a
departed member's number kept for its name, rooms, a token, a version, a
member gone silent, a machine started again taking its place back, the rate
limit, a request that is not a WebSocket.

What the members see is written as a transcript and compared with
tools/test-lan-switch.out (`-u` rewrites it). The same script drives any
implementation of the switch that listens the same way: the C one, and the
JavaScript one (site/play/switch.js, served by tools/switch-node.mjs: test
lan-switch-js), which must give the same answers.

  tools/test-lan-switch.py [-u] build/strata-switch
  tools/test-lan-switch.py "node tools/switch-node.mjs"
"""
import os, socket, struct, subprocess, sys, time, base64, select, shlex

here = os.path.dirname(os.path.abspath(__file__))
args = sys.argv[1:]
update = bool(args) and args[0] == "-u"
if update: args = args[1:]
if len(args) != 1: sys.exit(__doc__)
SWITCH = shlex.split(args[0])          # (a command: the switch and its first words)
NAME = "lan-switch-js" if any(w.endswith(".mjs") or w.endswith(".js") for w in SWITCH) else "lan-switch"
BASE = 50000 + os.getpid() % 2500 * 3          # a port range of its own (test-wasm: 40000..49999)
procs = []
out = []


def log(s):
    out.append(s)


def start(port, *opts):
    p = subprocess.Popen([*SWITCH, "-p", str(port), *opts], stderr=subprocess.PIPE)
    procs.append(p)
    t = time.time() + 5
    while time.time() < t:                     # ready when its TCP port takes a connection
        try:
            socket.create_connection(("127.0.0.1", port), 0.2).close()
            return p
        except OSError:
            time.sleep(0.05)
    sys.exit("strata-switch did not start")


# ---------------------------------------------------------------- packets
def csum(b):
    if len(b) % 2: b += b"\0"
    s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
    while s >> 16: s = (s & 0xffff) + (s >> 16)
    return ~s & 0xffff


def ip(a):
    return bytes(int(x) for x in a.split("."))


def ipv4(src, dst, proto, payload):
    h = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), 0, 0x4000, 64, proto, 0, ip(src), ip(dst))
    h = h[:10] + struct.pack("!H", csum(h)) + h[12:]
    return h + payload


def ping(src, dst, seq=1):
    m = struct.pack("!BBHHH", 8, 0, 0, 0x1234, seq) + b"strata"
    m = m[:2] + struct.pack("!H", csum(m)) + m[4:]
    return ipv4(src, dst, 1, m)


def udp(src, dst, sport, dport, data):
    return ipv4(src, dst, 17, struct.pack("!HHHH", sport, dport, 8 + len(data), 0) + data)


def syn(src, dst, sport, dport, seq):
    t = struct.pack("!HHIIBBHHH", sport, dport, seq, 0, 5 << 4, 0x02, 65535, 0, 0)
    return ipv4(src, dst, 6, t)


def dnsq(src, name, qtype=1, qid=0x4242, server="8.8.8.8"):
    q = struct.pack("!HHHHHH", qid, 0x0100, 1, 0, 0, 0)
    for l in name.split("."): q += bytes([len(l)]) + l.encode()
    q += b"\0" + struct.pack("!HH", qtype, 1)
    return udp(src, server, 40000, 53, q)


def a2s(b):
    return ".".join(str(x) for x in b)


def describe(p):
    """A packet as a line of the transcript; checks its checksums."""
    if not p or p[0] >> 4 != 4: return "not IPv4: %r" % p[:4]
    hl = (p[0] & 15) * 4
    bad = "" if csum(p[:hl]) == 0 else " BAD-IP-CHECKSUM"
    src, dst, pr = a2s(p[12:16]), a2s(p[16:20]), p[9]
    l = p[hl:]
    if pr == 1:
        if csum(bytes(l)) != 0: bad += " BAD-ICMP-CHECKSUM"
        return "icmp %s -> %s type %d seq %d%s" % (src, dst, l[0], struct.unpack("!H", l[6:8])[0], bad)
    if pr == 6:
        sp, dp, seq, ack, off, fl = struct.unpack("!HHIIBB", l[:14])
        ps = p[12:20] + struct.pack("!BBH", 0, 6, len(l))
        if csum(ps + bytes(l)) != 0: bad += " BAD-TCP-CHECKSUM"
        return "tcp %s:%d -> %s:%d seq %d ack %d flags %#x%s" % (src, sp, dst, dp, seq, ack, fl, bad)
    if pr == 17:
        sp, dp, ln, _ = struct.unpack("!HHHH", l[:8])
        d = l[8:ln]
        if sp == 53:
            qid, fl, qd, an = struct.unpack("!HHHH", d[:8])
            r = "dns %s -> %s id %#x rcode %d answers %d" % (src, dst, qid, fl & 15, an)
            if fl & 0x8000 == 0: r += " (not a response)"
            if an:
                o = 12
                while d[o]: o += 1 + d[o]
                o += 5                                   # the question
                r += " A " + a2s(d[o + 12:o + 16])
            return r + bad
        return "udp %s:%d -> %s:%d %r%s" % (src, sp, dst, dp, bytes(d), bad)
    return "ip proto %d %s -> %s%s" % (pr, src, dst, bad)


# ---------------------------------------------------------------- members
def hello_msg(name, room="", token="secret", want=0, ver=1):
    f = lambda s: bytes([len(s)]) + s.encode()
    return b"\0H" + bytes([ver, want]) + f(room) + f(name) + f(token)


class Member:
    def __init__(self, label):
        self.label = label
        self.members = None
        self.q = []

    def note(self, m):
        """Control messages are kept or noted; packets are queued."""
        if m[:2] == b"\0M":
            c, o, l = m[2], 3, []
            for _ in range(c):
                n, ln = m[o], m[o + 1]
                l.append("%d %s" % (n, m[o + 2:o + 2 + ln].decode()))
                o += 2 + ln
            self.members = ", ".join(l)
        else:
            self.q.append(m)

    def recv(self, t=1.0):
        end = time.time() + t
        while not self.q:
            left = end - time.time()
            if left <= 0: return None
            for m in self.poll(left): self.note(m)
        return self.q.pop(0)

    def drain(self, t=0.3):
        """What arrives within t seconds."""
        got = []
        end = time.time() + t
        while time.time() < end:
            m = self.recv(end - time.time())
            if m is not None: got.append(m)
        return got

    def join(self, name, **kw):
        for _ in range(10):
            self.send(hello_msg(name, **kw))
            m = self.recv(0.5)
            if m is None: continue
            if m[:2] == b"\0A":
                self.n, self.name = m[3], m[5:5 + m[4]].decode()
                self.addr = "10.0.0.%d" % self.n
                log("%s: welcome: %s, 10.0.0.%d" % (self.label, self.name, self.n))
            elif m[:2] == b"\0E":
                log("%s: refused: %s" % (self.label, m[2:].decode()))
            else:
                log("%s: unexpected %r" % (self.label, m[:8]))
            return
        log("%s: no answer to hello" % self.label)

    def show_members(self):
        self.drain(0.2)
        log("%s sees: %s" % (self.label, self.members))

    def expect(self, what, t=1.0):
        m = self.recv(t)
        log("%s %s: %s" % (self.label, what, "nothing" if m is None else describe(m) if m[0] else repr(m)))

    def expect_none(self, what, t=0.3):
        got = self.drain(t)
        log("%s %s: %s" % (self.label, what, "nothing" if not got else "; ".join(describe(m) for m in got)))


class Udp(Member):
    def __init__(self, label, port):
        super().__init__(label)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(("127.0.0.1", 0))
        self.s.connect(("127.0.0.1", port))

    def send(self, b): self.s.send(b)

    def poll(self, t):
        r, _, _ = select.select([self.s], [], [], t)
        return [self.s.recv(8192)] if r else []

    def close(self): self.s.close()


class Ws(Member):
    def __init__(self, label, port):
        super().__init__(label)
        self.s = socket.create_connection(("127.0.0.1", port))
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(("GET / HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % key).encode())
        self.buf = b""
        while b"\r\n\r\n" not in self.buf: self.buf += self.s.recv(4096)
        head, self.buf = self.buf.split(b"\r\n\r\n", 1)
        self.ok = head.startswith(b"HTTP/1.1 101")

    def send(self, b):
        mk = os.urandom(4)
        n = len(b)
        h = bytes([0x82]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack("!H", n))
        self.s.sendall(h + mk + bytes(x ^ mk[i & 3] for i, x in enumerate(b)))

    def poll(self, t):
        got = []
        end = time.time() + t
        while True:
            while len(self.buf) >= 2:
                n, o = self.buf[1] & 127, 2
                if n == 126:
                    if len(self.buf) < 4: break
                    n, o = struct.unpack("!H", self.buf[2:4])[0], 4
                if len(self.buf) < o + n: break
                if self.buf[0] & 15 == 2: got.append(self.buf[o:o + n])
                self.buf = self.buf[o + n:]
            if got: return got
            left = end - time.time()
            if left <= 0: return got
            r, _, _ = select.select([self.s], [], [], left)
            if not r: return got
            d = self.s.recv(65536)
            if not d: return got
            self.buf += d

    def close(self): self.s.close()


# ---------------------------------------------------------------- the script
try:
    P = BASE
    start(P, "-t", "secret", "-i", "30", "-k", "30")

    log("-- hello, names, numbers")
    a = Udp("alpha", P); a.join("Alpha")
    b = Ws("beta", P); log("beta: websocket handshake %s" % ("ok" if b.ok else "FAILED")); b.join("beta")
    g = Udp("gamma", P); g.join("beta")
    a.show_members()
    b.show_members()

    log("-- packets between members")
    a.send(ping(a.addr, b.addr, 1)); b.expect("gets")
    b.send(ping(b.addr, a.addr, 2)); a.expect("gets")
    a.send(udp(a.addr, g.addr, 5000, 7, b"hello gamma")); g.expect("gets")
    big = udp(g.addr, b.addr, 6000, 9, b"x" * 1400)
    g.send(big); m = b.recv(); log("beta gets the 1428-byte packet whole: %s" % (m == big))

    log("-- a spoofed source")
    a.send(udp(b.addr, g.addr, 5000, 7, b"from beta?")); g.expect_none("gets")

    log("-- broadcast")
    b.send(udp(b.addr, "10.0.0.255", 7000, 7, b"to all")); a.expect("gets"); g.expect("gets"); b.expect_none("gets")
    b.send(udp(b.addr, "255.255.255.255", 7000, 7, b"to all again")); a.expect("gets"); g.expect("gets")

    log("-- names")
    for name, qt in [("beta.lan", 1), ("BETA", 1), ("beta-2.lan", 1), ("self.lan", 1), ("switch.lan", 1), ("beta.lan", 28),
                     ("nobody.lan", 1), ("example.com", 1)]:
        a.send(dnsq(a.addr, name, qt)); a.expect("asks %s (type %d)" % (name, qt))
    g.send(dnsq(g.addr, "self.lan", 1, server="1.1.1.1")); g.expect("asks self.lan of 1.1.1.1")

    log("-- the switch itself, absent addresses")
    a.send(ping(a.addr, "10.0.0.62", 3)); a.expect("pings the switch")
    a.send(udp(a.addr, "10.0.0.62", 41000, 8766, b"self")); m = a.recv(); log("alpha asks the switch who it is: %r" % (bytes(m[28:]) if m else None))
    b.send(udp(b.addr, "10.0.0.62", 41001, 8766, b"members")); m = b.recv(); log("beta asks for the members: %r" % (bytes(m[28:]) if m else None))
    a.send(syn(a.addr, "10.0.0.40", 49152, 80, 1000)); a.expect("connects to 10.0.0.40:80")
    a.send(syn(a.addr, "93.184.216.34", 49153, 443, 7)); a.expect("connects to 93.184.216.34:443")
    a.send(udp(a.addr, "10.0.0.40", 5000, 7, b"anyone?")); a.expect_none("sends a datagram to 10.0.0.40")
    a.send(ping(a.addr, a.addr, 4)); a.expect_none("pings itself through the switch")

    log("-- keep-alive, bye, a number kept for its name")
    a.send(b"\0K"); m = a.recv(); log("alpha keep-alive answered: %s" % (m == b"\0K"))
    g.send(b"\0B"); g.close()
    a.show_members()
    d = Udp("delta", P); d.join("delta")
    g2 = Udp("gamma again", P); g2.join("beta-2")
    e = Udp("epsilon", P); e.join("epsilon", want=10)
    z = Udp("zeta", P); z.join("zeta", want=1)
    hw = Udp("unnamed", P); hw.join("")
    a.show_members()
    log("-- the hello again (a lost welcome)")
    d.join("delta")

    log("-- the same machine started again (no bye: killed), from a new socket on this computer")
    k1 = Udp("kilo", P); k1.join("kilo", want=20)
    k2 = Udp("kilo restarted", P); k2.join("kilo", want=20)
    a.show_members()
    k2.send(ping(k2.addr, a.addr, 9)); a.expect("gets")
    a.send(ping(a.addr, "10.0.0.20", 10)); k2.expect("gets"); k1.expect_none("(the old one) gets")

    log("-- rooms")
    r = Ws("red", P); r.join("alpha", room="red")
    r.send(ping(r.addr, "10.0.0.2", 5)); r.expect_none("pings 10.0.0.2 (nobody in its room)"); b.expect_none("gets")
    r.send(dnsq(r.addr, "beta.lan")); r.expect("asks beta.lan")
    r.show_members()

    log("-- refused")
    x = Udp("wrong token", P); x.join("x", token="nope")
    v = Udp("version 2", P); v.join("v", ver=2)
    s = socket.create_connection(("127.0.0.1", P))
    s.sendall(b"GET / HTTP/1.1\r\nHost: x\r\n\r\n")
    log("plain HTTP gets: %s" % s.recv(100).split(b"\r\n")[0].decode())
    s.close()
    pk = Udp("no hello", P); pk.send(ping("10.0.0.7", a.addr)); a.expect_none("gets a packet from a stranger")

    log("-- a member gone silent (another switch: -i 1 -k 1)")
    start(P + 1, "-i", "1", "-k", "1")
    s1 = Ws("watcher", P + 1); s1.join("watcher", token="")
    s2 = Udp("sleeper", P + 1); s2.join("sleeper", token="")
    s1.show_members()
    time.sleep(1.6)
    s1.show_members()
    time.sleep(1.4)
    s3 = Udp("newcomer", P + 1); s3.join("newcomer", token="")

    log("-- the rate limit (another switch: -r 5)")
    start(P + 2, "-r", "5")
    f1 = Udp("fast", P + 2); f1.join("fast", token="")
    f2 = Udp("slow", P + 2); f2.join("slow", token="")
    for i in range(20): f1.send(ping(f1.addr, f2.addr, 100 + i))
    got = [m for m in f2.drain(0.5) if m[0] >> 4 == 4]
    log("slow gets %s of a burst of 20" % ("5 or 6" if len(got) in (5, 6) else len(got)))
finally:
    for p in procs: p.terminate()
    errs = []
    for p in procs:
        try: errs.append(p.communicate(timeout=5)[1].decode())
        except Exception: p.kill()

exp = os.path.join(here, "test-lan-switch.out")
text = "\n".join(out) + "\n"
if update:
    open(exp, "w").write(text)
    print("test-lan-switch: wrote %s" % exp)
    sys.exit(0)
want = open(exp).read() if os.path.exists(exp) else ""
if text != want:
    import difflib
    sys.stdout.writelines(difflib.unified_diff(want.splitlines(True), text.splitlines(True), "expected", "got"))
    print("--- the switches' logs\n" + "\n".join(errs))
    print("%-14s FAIL  the members saw something else (above)" % NAME)
    sys.exit(1)
print("%-14s OK    %d lines: names, numbers, packets, spoofing, broadcast, DNS, refusals, rooms, limits" % (NAME, len(out)))
