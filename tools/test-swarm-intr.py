#!/usr/bin/env python3
"""Ctrl-C through swarm (os/progs/on.s, os/servers/swarm.s): two emulators on
a switch's LAN, their consoles on pseudo-terminals so that a 0x03 written to
one is the break key (as a person's Ctrl-C). From alpha:

  - `on beta spin`, Ctrl-C: spin, which does not catch interrupts, dies on
    beta (beta's ps no longer has it) and `on` exits 130, as the shell gives
    a program killed with Ctrl-C;
  - `on beta ping 127.0.0.1`, Ctrl-C: ping catches it there and ends with its
    summary, exit 0 (SIGNAL is an interrupt, not a kill);
  - `on beta sh`, Ctrl-C twice: a shell takes the first, the second kills it
    there (KILL): 130.

   python3 tools/test-swarm-intr.py build/bootrom.stx
"""
import os, pty, re, select, shutil, subprocess, sys, tempfile, time

here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
b = os.path.join(here, os.environ.get("BUILD", "build"))
rom = sys.argv[1] if len(sys.argv) > 1 else os.path.join(b, "bootrom.stx")
tmp = tempfile.mkdtemp()
port = 63000 + os.getpid() % 1000                     # (a range of its own)
sw = subprocess.Popen([f"{b}/strata-switch", "-a", "127.0.0.1", "-p", str(port)],
                      stderr=open(f"{tmp}/switch.log", "w"))
m = {}                                                # name -> [pid, pty fd, output]


def start(name, ip):
    shutil.copy(f"{b}/disk-lan.img", f"{tmp}/{name}.img")
    pid, fd = pty.fork()
    if pid == 0:
        os.execv(f"{b}/strata-emu", ["strata-emu", "-c", "12", "-g", "none", "-N",
                 f"lan:127.0.0.1:{port},name={name},ip={ip},nostart",
                 "-d", f"{tmp}/{name}.img", rom])
    m[name] = [pid, fd, b""]


def pump(t):
    end = time.time() + t
    while time.time() < end:
        r, _, _ = select.select([v[1] for v in m.values()], [], [], 0.05)
        for v in m.values():
            if v[1] in r:
                try:
                    v[2] += os.read(v[1], 65536)
                except OSError:
                    pass


def text(name):
    return m[name][2].decode("latin1").replace("\r", "")


def until(name, pat, t=60, since=0):
    end = time.time() + t
    while time.time() < end:
        if re.search(pat, text(name)[since:], re.M):
            return True
        pump(0.1)
    return False


def typ(name, s):
    for ch in s.encode():
        os.write(m[name][1], bytes([ch]))
        time.sleep(0.005)


def brk(name):
    os.write(m[name][1], b"\x03")


fails = []
try:
    start("beta", 2)
    time.sleep(0.3)
    start("alpha", 1)
    if not (until("alpha", r"swarm: port") and until("beta", r"swarm: port")):
        fails.append("the machines' swarms did not start")
    pump(3)
    # 1. a far program that does not catch interrupts: killed
    typ("alpha", "on beta spin\r")
    if not until("alpha", r"\.\.\.\.\.", 20):
        fails.append("on beta spin: no output")
    brk("alpha")
    typ("alpha", "echo spin: $?\r")
    if not until("alpha", r"^spin: 130$", 20):
        fails.append("on beta spin, Ctrl-C: not ended with 130")
    pump(1)
    n = len(text("beta"))
    typ("beta", "ps\r")
    until("beta", r"\d+ +\d+ +\w+ .* ps$", 15, n)
    if re.search(r" spin$", text("beta")[n:], re.M):
        fails.append("spin still runs on beta after the Ctrl-C")
    # 2. one that catches them: it ends as it chooses
    typ("alpha", "on beta ping 127.0.0.1\r")
    if not until("alpha", r"bytes from 127\.0\.0\.1", 20):
        fails.append("on beta ping: no replies")
    brk("alpha")
    typ("alpha", "echo ping: $?\r")
    if not until("alpha", r"^ping: 0$", 20):
        fails.append("on beta ping, Ctrl-C: not ended by itself (0)")
    if not re.search(r"^--- 127\.0\.0\.1", text("alpha"), re.M):
        fails.append("on beta ping, Ctrl-C: no summary (it did not catch it)")
    # 3. one that takes the first: the second kills it
    n = len(text("alpha"))
    typ("alpha", "on beta sh\r")
    pump(3)
    brk("alpha")
    pump(1.5)
    if re.search(r"exit 130|^\[130\]", text("alpha")[n:], re.M):
        fails.append("on beta sh: the first Ctrl-C ended it (the shell takes one)")
    brk("alpha")
    typ("alpha", "echo sh: $?\r")
    if not until("alpha", r"^sh: 130$", 20):
        fails.append("on beta sh, Ctrl-C twice: not killed (130)")
    pump(1)
finally:
    for v in m.values():
        try:
            os.kill(v[0], 9)
            os.waitpid(v[0], 0)
        except OSError:
            pass
    sw.kill()
    sw.wait()

if fails:
    print(f"{'swarm-intr':<14} FAIL")
    for f in fails:
        print("  " + f)
    for name in m:
        print(f"---- {name}")
        print(re.sub(r"\.{20,}", "...", text(name))[-2500:])
    shutil.rmtree(tmp, ignore_errors=True)
    sys.exit(1)
print(f"{'swarm-intr':<14} OK    Ctrl-C to a far program: killed (130), caught (ping's summary), twice (sh)")
shutil.rmtree(tmp, ignore_errors=True)
