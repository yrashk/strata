# StrataOS messages between machines, and a shared execution swarm: survey and plan

Status: all five decisions are taken (section 4, 2026-11-28). A first cut of
steps 0, 1 and 3 is built (2026-11-28; `doc/strataos.md` 2.14, test `swarm`,
`make swarm-demo`), with these differences from the design below: a server
any program can be (its image says so: `"SERV"` after `"SYS2"`; or `-s`,
SPAWN mode bit 2, for one that does not) takes an empty core of its own, as
`ws` does, rather than an index on a shared core, and the registry holds 16
names of up to 24 bytes (the wire and CALL carry 24-byte server names), not
32 of 8 (no reserved names yet); `swarm` is the server of an empty
core of its own too, and keeps `net`'s endpoint in c3 (so it offers no tty),
instead of index 1 on `net`'s core; there is no binding number in word 56:
`at` uses SPAWN mode bit 3 (the child's c2 is swarm's) and BIND by pid, and
other programs call through CALL, which names the machine and server in its
data (`os/lib/swarmc.s`); the wire's frame is as in 2.3 but a CALL carries
its data's bytes explicitly; one call goes out at a time (calls in are
served meanwhile) instead of PARKed calls numbered and overlapping;
`/etc/exports` names servers (`NAME`, `NAME ro`) without the machines
column, and the LAN disks carry it instead of `make lan` writing it; `on`
passes standard input and Ctrl-C (SIGNAL, then KILL) through ops of the far
`swarm` (IN, SIG) rather than a pipe and CANCEL across machines; instead of
liveness pings (a 5 s deadline per call), a far job nobody asks about for
15 s is killed, and a connection that goes takes its jobs and fs handles;
GONE is sent on `at`'s UNBIND; `at` copies a program only the far machine
has into `/.at-PID`; no `swarm` status command;
`rcat` and `greet` are extra programs. Stage 2 (attachments), 4 (the pool,
`/net/`), and steps 5 and 6 are not started. The survey describes `main` at
commit 6b5059d (2026-11-27) and, for the LAN, the branch
`claude/strateos-multi-vm-networking-4b6530` at db74604 (2026-11-28), where
`tools/strata-switch.c`, `-N lan` and `make lan` / `make wlan` live
(`doc/lan-proposal.md` on that branch). Line numbers are those commits'.

The goal: a program on one StrataOS machine calls a server on another the
way it calls a local one (`cat` of a file on `beta`, `beta`'s console),
starts programs on other machines (`on beta CMD`, pipelines across
machines), and, last, the machines of a LAN become one pool of cores that
work can be spread over: a **swarm**.

## 1. What exists

### 1.1 A call

A call is a **lent buffer**, not a copied message (`os/lib/sys.s:5-12`,
`doc/strataos.md` 2.3, line 895):

- Every program owns a 4 KiB message buffer, the last 4 KiB of its arena,
  in c5. It writes a 64-byte header into it: 0 op, 8 handle, 16 length,
  24 mode, 32 result, **40 the sender's pid**, 48 which of the core's
  servers it is for (`0x53 << 56 | index`), 56..63 reserved; data from 64,
  at most 4032 bytes (`SYS_MAX`, `sys.s:150`; header at `sys.s:14-17`).
- `sys_msg` (`sys.s:251`) writes the header, sends the buffer with
  `csend c5, cE` through a send-only endpoint in register cE (a jump table
  over c1..c4, c6, c7: `sys.s:265-297`) and waits with `svc` WAIT_REPLY,
  no timeout (`sys.s:300`). The buffer leaves the program: it holds
  nothing until the server gives it back with the result in word 32.
- The receiving core's dispatcher **stamps the sender's pid** into word 40
  (`doc/strataos.md:971`, rule 5 of "Demultiplexing"); servers trust it.
  A process cannot forge another's request, because it does not hold the
  memory that identifies it (`doc/strataos.md:976-979`).
- **Endpoints name a core, not a server or a client.** The kernel mints
  them (`cmkep`) for the core where a server runs; up to four servers share
  a core and word 48 picks one (`doc/strataos.md:515-528`). An endpoint
  carries no badge: a server cannot tell two clients' endpoints apart, only
  the stamped pid.
- A server may **forward** a request it holds to another server (REPLY
  with the other core as the token), which then answers the program
  itself: `fs` does this with DBGET, DBSCAN and DBBATCH to `db`
  (`doc/strataos.md:529-542`). The sender stamped is still the program.
- A server always answers: a request queued or parked at a server that
  ends goes back with -1; a request whose owner dies faults the server's
  next transfer and `srv_guard` drops it (`doc/strataos.md:980-990`,
  `os/lib/srv.s:42`). Results are shared by every server: -1 failed,
  -2 interrupted, ..., **-8 timed out** (`sys.s:17-19`,
  `doc/strataos.md:1056-1058`).

Cost: a 50-byte WRITE to `tty` by message is 35,353 cycles of the writer on
the RTL (8 cores, `-T virtual`), against 1,995 through a console ring
(`doc/strataos.md:1045-1046`).

### 1.2 Handles

A handle is a small number (8 per process, `NHAND`, `sys.s:152`) whose
entry is **{server register, server id}** (`sys_htab`, `sys.s:168`; comment
at `sys.s:40-42`): 2 fs, 3 tty, 4 pipe, 6 a socket of `net`. READ, WRITE
and CLOSE go to the handle's register with the id in word 8 (`sys_read`,
`sys.s:500`). A **descriptor** packs it as `register << 32 | id`
(`sys_hdesc`, `sys.s:459`; `sys_hset`, `sys.s:478`), and that is how
`sys_spawn` (`sys.s:799`) passes the parent's handles to a child as its
0, 1, 2: three descriptors in SPAWN's data, before the command line
(`doc/strataos.md:1080`). Servers keep handles **per pid**: `proc` tells
every server that keeps handles of a child's inherited ones (36 DUPS) and
of a process's end (37 CLEANUP) or interruption (38 CANCEL)
(`doc/strataos.md:1095-1098`). Sockets are not passed to children
(`doc/strataos.md:1984`).

### 1.3 Names: LOOKUP and REGISTER

`proc` keeps the registry: 8 names of 8 bytes, each with `core | pid << 8`
(`os/servers/proc.s:116`, `:122`). LOOKUP (op 25) answers with a send-only
endpoint to the name's core, minted with the reply, in the caller's c6
(`proc.s:1693-1714`; `doc/strataos.md:1087`); `sys_lookup` (`sys.s:985`)
moves it to the register asked for (2..7, not c1 or c5) and clears the copy
in c6 (`sys.s:1030`). The boot names are proc, dev, fs, tty, pipe
(`proc.s:171-175`, registered at `proc.s:234-282`); `ws` and `net` add
theirs when they run. So **seven of the eight slots are taken** on a machine
running both.

REGISTER (op 29, `proc.s:1716`; `sys_register`, `sys.s:1038`) is **not open
to any process**, contrary to what the question assumed: it answers -5
unless the caller was started as its core's server (flag EF_SERVER or
EF_USRV, `proc.s:1736-1738`), and SPAWN makes only two programs a core's
server, those named exactly `ws` and `net` (`proc.s:1143-1165`, `netname`
at `:1228`). The reason is mechanical, not a policy: a request reaches the
**server of a core** (dispatcher rule 5), so a name must be the server of
the core its endpoint names. Opening REGISTER to any program means letting
SPAWN make any program a core's server (a flag of SPAWN, or a `serve`
command), which costs a core, or index 1..3 on a shared core. Decided
(2026-11-28): it is opened, section 2.0 and plan step 0.

### 1.4 Attachments

A request may carry **one** capability and a reply **two**
(`sys.s:27-39`, `doc/strataos.md:910-920`). A request's attachment reaches
the server in c7; a reply's arrive in the caller's c6, then c7 (replacing
the clock). A client attaches only with `sys_msga` (`sys.s:328`), which
uses `svc` SEND so the attachment and its buffer leave together. What is
attached today:

| op | what travels | which way the bytes go | how many |
|---|---|---|---|
| fs LOADIMG (`os/spec/fs.toml:233`) | the new process's arena | server → arena | the file's size (the result), at most `handle`, at offset `mode` bits 0..31 |
| fs READALL (`fs.toml:289`) | an arena | server → arena | the result, at most `length`, at offset `mode` |
| fs WRITEALL (`fs.toml:307`) | an arena | arena → server | `length`, from offset `mode` |
| ws DAMAGE (`os/spec/ws.toml:49`) | a band of pixels | band → server | `stride × h` from offset 0 (data words) |
| blk reads and writes (`blk.toml:34`, `:53`, `:101`) | a buffer | either | the block's bytes |
| proc MORE / LESS, kernel MEMORY / CREATE / FREE | an arena itself | none: the capability *is* the point | |
| dev GRANT_FB, GETNET, pointer, sound, blk, tty, RINGS (`dev.toml`) | device capabilities, the framebuffer, T2 rings | none: hardware | |
| proc LOOKUP, CREATE's reply | an endpoint | none | |

Lent memory comes back with the reply (`attachments = { c6 = "the arena,
given back" }`). Two kinds, then: **memory lent for the call**, whose
bytes could be copied to another machine and back, and **capabilities that
are the result** (arenas, endpoints, devices), which cannot leave the
machine: StrataOS capabilities are hardware-tagged registers, not numbers.

### 1.5 Four registers for endpoints

A time-shared program's c0..c7 survive a context switch; c8..c15 do not
(`sys.s:20-25`). c1..c4 are the endpoints of proc, fs, tty and pipe, c5 the
buffer, c7 the clock, so a looked-up server has **c6** (or c2..c4, given
up): `net_init` puts `net`'s endpoint there, `NET_EP = 6` (`sys.s:1902`,
`:1916`), and a program using the network must then make no call that
returns a capability (`sys.s:1871-1875`). The Forth, with c0..c7 all in use,
looks `net` up again before each request (`doc/strataos.md:2014-2018`). A
remote server will need a register too; c6 is already `net`'s.

### 1.6 The specifications

`os/spec/*.toml` (format: `os/spec/README.md`; reader and checker:
`tools/osspec.py`) describe every op: header words used, data fields with
types and sizes (`u8`..`u64`, `bytes`, `text`, `pad`, `repeat`), result,
errors, and, for capabilities, `attachment` in the request and
`attachments = { c6 = ..., c7 = ... }` in the reply (`osspec.py:30-31`).
The test `web-os` checks the files against the servers' dispatch code.

**Enough to marshal data, not attachments.** The data fields are typed
and ordered, so a proxy could check or convert them (it does not need to:
both ends are Strata, little-endian, one format). But `attachment` is
**prose**: "the arena, lent for the call" says neither that the bytes flow
from the server into the arena (LOADIMG, READALL) or the other way
(WRITEALL, DAMAGE), nor where in the arena or how many: that is in other
fields' sentences ("mode: the offset in the arena", "handle: the most bytes
the arena takes"). Nothing marks which attachments are data and which are
capabilities that cannot be proxied. Stage 2 adds those three facts as
fields.

### 1.7 The LAN

On the LAN branch, `tools/strata-switch.c` is a switch that machines join
(`-N lan`, `common/net.h:41-45`, `:159-200`): each is 10.0.0.n, named
`NAME.lan` by the switch's DNS (`strata-switch.c:428-470`); a packet whose
source is not its member's address is dropped (`:492`), so **on one switch
an address names a machine**; 10.0.0.255 reaches every member of the room
(`:499-503`); a SYN to an absent address is refused at once (`:397-412`).
The guest's `net` (`os/servers/net.s`) gives TCP with 8 sockets in all,
each a **1 KiB** receive ring and 1 KiB send buffer, segments of 1 KiB
(`net.s:86-91`), retransmission from 250 ms doubling to 8 s, 8 times, then
a reset (`doc/strataos.md:1931-1938`); UDP datagrams of 1472 bytes. Its
D-LS is 39,096 of 40 KiB (`doc/strataos.md:1949`): its buffers cannot grow
in the D-LS.

### 1.8 What is missing

1. A way for a request to leave the machine: endpoints reach cores of this
   machine only.
2. A name for a remote server, and a register to hold it.
3. Lent memory crosses no wire; capability results cannot.
4. A remote principal: on the far machine every request would be stamped
   with the pid of whatever relays it.
5. Spawning elsewhere, and the far child's standard handles.
6. Knowing the other machines and their free cores.

## 2. Design

### 2.0 Any program can be a server (decided)

Before anything remote, REGISTER opens to every program (decision 1):

- **Starting one.** SPAWN mode bit 2 (the shell's `-s`, like its `-m N`):
  `proc` creates the program as server **index 1..3** of a core that
  already has a server, with flag EF_USRV, so it may REGISTER. It is an
  ordinary child of its parent (WAIT, KILL, Ctrl-C), as `ws` is. Which
  core: the lowest server core with a free index, never `fs`'s from 8
  cores on (`db` trusts requests from that core, `doc/strataos.md:526-528`)
  nor a core marked alone (`tty`'s, `net`'s), and at most one user server
  per core, since a core's servers share one queue of 16 requests
  (`doc/strataos.md:969`). None free: -5.
- **The index travels.** The registry entry keeps the index next to core
  and pid; LOOKUP gives it back in data[0]. `sys_lookup` notes it per
  register (`sys_epix`, 8 bytes), and `sys_msg` / `sys_msga` write header
  word 48 from it (`0x53 << 56 | index`, or 0), clearing word 56 at the
  same time (2.2). A handle's descriptor carries the index in bits 28..31
  of the id word (server ids stay below 2^28), so a handle to a user server
  works with `sys_read`, `sys_write` and `sys_close` like any other.
- **The registry** grows from 8 to 32 names (`NREG`, `proc.s:116`: 384
  bytes more of `proc`'s D-LS). The system's names (proc, dev, fs, tty,
  pipe, db, blk, ws, net, swarm) are **reserved**: only the program `proc`
  started for that name may take it (-5 otherwise), so a user server cannot
  stand in for `fs`. A user name dies with its process, as today.
- **Writing one** is what `os/lib/srv.s` already gives the system's
  servers (`sys_server`, RECEIVE, REPLY, PARK, `srv_guard`); an example,
  `os/progs/greetd.s`, answers one op.
- **The limit that stays:** a program has c6 for one looked-up endpoint
  (1.5). A program that talks to `net` and to a user server on another
  core keeps one of them in c6 and looks the other up before each call (a
  `proc` round trip, as the Forth does for `net`). The index trick only
  shares a register between servers *of the same core*; that is why
  `swarm` goes on `net`'s core (2.2).

A user server is then reachable from other machines as `NAME@MACHINE`
(stage 1) once that machine's exports name it (2.9).

### 2.1 One idea: a proxy server per machine

Each machine runs **`swarm`**, an on-demand server started with `net`'s
help: `proc` creates a program named exactly `swarm` as **server index 1 on
`net`'s core** (2.0's mechanism, with this one placement by name, the only
user-index server on a core marked alone), and starts `net` first if none
runs. It REGISTERs "swarm". It is two things:

- **the way out**: local programs send it requests meant for a remote
  server; it sends them over the LAN to the `swarm` of that machine and
  gives the answer back as its own reply;
- **the way in**: it takes requests from remote `swarm`s and makes them, as
  itself, to its own machine's servers, then sends back what came.

No kernel change: a remote call is a local call to `swarm`, which is a
client of `net` and of the far machine's servers. The kernel's guarantee,
that every request is answered, holds because `swarm` answers every request
it holds, with -8 when the far side is gone (2.7). Prior systems that put
this in the kernel (QNX's Qnet, Sprite) had copied messages to start with;
a lent buffer cannot cross a wire, so a proxy that copies it is the
natural place in StrataOS (2.9).

### 2.2 Naming remote servers

**`NAME@MACHINE`**, MACHINE a LAN name (`beta`, i.e. `beta.lan`) or an
address: `fs@beta`, `tty@beta`, `proc@beta`. LOOKUP of a name with `@` is
answered by `proc` with an endpoint to `swarm`'s core (starting `swarm` if
none runs, as `net_init` does for `net`), after `proc` asks `swarm` to make
a **binding**: `swarm` op BIND (caller pid, "fs", "beta") → a binding
number b, 1..15. Since endpoints carry no badge (1.1), the binding rides in
the request, in header word 56 (reserved for clients today; `fs` uses it
only when forwarding to `db`): `sys_msg` and `sys_msga` gain a binding
argument through a variant, `sys_msgb`, and both clear word 56 otherwise
(today the D-LS copy of the last reply's header is sent back as is,
`sys.s:253-259`, so words 48..63 carry stale values). `swarm` keys
bindings by (stamped pid, b): one process cannot use another's binding,
and all of a process's bindings die with its CLEANUP.

**Binding 0** is a process's *default*: a process whose binding 0 names
`fs@beta`, and whose c2 is `swarm`'s endpoint instead of `fs`'s, does every
file operation on `beta` with no change to the program. SPAWN can already
give a child chosen endpoints (CREATE takes the core numbers of c1..c4,
`doc/strataos.md:1065`); a new SPAWN mode bit asks for c2 → `swarm` with a
binding made for the child. That is `at beta ls /` (stage 1): the local
`ls`, beta's files: Plan 9's `import`, for one server.

**The register.** A program that keeps a remote endpoint needs a register
(1.5). There were three ways; decided (decision 2): the second, with the
third for files in stage 4.

1. c6, as `net`: a program uses the network or remote servers, not both
   (they conflict today for the same reason two `net_init`s would);
2. `swarm` as **server index 1 on `net`'s core**: one endpoint in c6
   reaches both, word 48 picks (`0x53 << 56 | 1`); a handle descriptor
   gains the index (2.0: register 6, id, index in bits 28..31 of the id
   word), and `swarm`'s ids and `net`'s socket ids never collide. `net`'s
   core is "alone" (no programs placed), which suits `swarm` (mostly
   waiting); `net`'s RX latency is what to watch, since `swarm`'s copying
   runs on the same core;
3. through `fs`'s forwarding (stage 4's `/net/beta/...`): file operations
   need no register at all.

So a program holds `net` and every remote server in one register, c6, and
stage 1 already works that way (it needs plan step 0).

### 2.3 The wire

`swarm` talks to each peer machine over **one TCP connection** to port
5640 (9P's 564, times ten), opened on first use and kept, so a LAN of n
machines costs each `swarm` at most n − 1 of `net`'s 8 sockets (decision
4.3 on the limit). A frame:

```
u32 length (of what follows)   u32 kind | flags   u64 call id
kind 1 CALL:    u64 binding's server name (8 bytes, as the registry's)
                u64 remote pid (the caller, for the principal and CANCEL)
                the 64-byte header (word 40 ignored: the far swarm stamps)
                the data (length from the header, at most 4032)
                [stage 2: lent bytes, if the spec says they flow in]
kind 2 REPLY:   the 64-byte header (result in word 32), the data,
                [stage 2: lent bytes, if they flow out]
kind 3 GONE:    u64 remote pid (CLEANUP: it ended; close its handles)
kind 4 CANCEL:  u64 remote pid (it was interrupted: answer its calls -2)
kind 5 HELLO / 6 PING / 7 PONG: name, version, cores (stage 4: free cores)
```

Little-endian, as Strata is: both ends are StrataOS, so the header and
data are copied as bytes, with no per-op encoding. Calls are numbered and
**several may be out at once** on one connection (a READ on a far pipe
waits while other calls go on), so `swarm` PARKs each request it relays
and UNPARKs it when the REPLY with its id comes (the way `pipe` parks an
empty read). The far `swarm` makes the call from a pool of its own message
buffers (see 2.8 on what one server can have outstanding).

### 2.4 The first remote calls (stage 1: data only)

Ops that carry no capability: fs OPEN, READ, WRITE, CLOSE, QUERY, TAGS2,
STAT, STATFS; tty READ, WRITE; proc PS, INFO, CORES. A request with an
attachment, or an op whose spec says its reply brings a capability, is
answered -5 by the local `swarm` without leaving the machine. Programs:

- `at MACHINE CMD`: CMD runs here with c2 bound to `fs@MACHINE` (2.2):
  `at beta ls /`, `at beta cat /etc/motd`, `at beta nav` (a remote file
  navigator for free). CMD's program image is loaded locally first
  (`proc`'s LOADIMG goes to the local `fs` before the binding is set).
- **A remote console**, in its stage-1 form: `rwrite tty@beta` writes
  its stdin to beta's console (`tty` WRITE to beta's handle 1), so
  `echo hi | rwrite tty@beta` shows on beta's screen. Reading beta's
  console is not offered: its input belongs to whoever sits at beta. The
  useful remote console, a shell on beta whose terminal is here
  (`on beta sh`), needs remote spawn: stage 3.
- `swarm` with no arguments prints the peers: name, address, calls made,
  bytes, round trip.

### 2.5 Attachments, driven by the spec (stage 2)

Each `attachment` in `os/spec/` gains three fields; `tools/osspec.py`
requires them, and the test `web-os` fails on an attachment without them:

```toml
attachment = "the arena, lent for the call"
lend = { flows = "out", at = "mode:0-31", bytes = "result", most = "handle" }
# flows: "in" (caller's bytes to the server), "out" (server's into the
#   caller's memory), "both", or "local" (a capability: never proxied)
# at: where in the lent memory (a header word, bits, or "0")
# bytes: how many (a header word, the result, or an expression of data
#   fields: ws DAMAGE is "stride*h", stride 0 meaning w*4)
# most: the bound on "out" bytes known before the call
```

From these, `tools/osspec.py --lend OUT` writes a table (as `--table`
writes the debugger's, `osspec.py:5-10`) that is assembled into `swarm`:
per (server, op) the rule. Then:

- **in**: the local `swarm` reads `bytes` from the lent memory (it holds it
  in c7 while the request is parked; it reads through its D-LS in 4 KiB
  pieces with `tget`), sends them after the CALL; the far `swarm` takes an
  extra arena (`proc` MORE, `doc/strataos.md:1092`, kept between calls),
  writes the bytes in at the same offset, and lends *that* to its server.
- **out**: the far `swarm` lends its arena, then sends back `bytes` of it
  after the REPLY; the local `swarm` writes them into the caller's lent
  memory and gives it back with the reply. `most` bounds what the far side
  may send (a far server answering more than the caller lent is an error:
  -1, nothing written).
- **local**: -5, as in stage 1. MORE, LOOKUP, GRANT_FB, GETNET, CREATE and
  the like never cross.

A lend is bounded by `swarm`'s scratch arena (1 MiB at first; larger
lends -6). Copying is the cost: LOADIMG of a 200 KiB program from `beta`
moves 200 KiB over TCP (2.8 on what that costs). What this gives: remote
`ws` (a window on `alpha`'s screen drawn by a program on `beta`: DAMAGE's
bands flow in), program images loaded from another machine's disk, and
READALL / WRITEALL of whole files.

### 2.6 Remote spawn, `on MACHINE CMD`, and pipelines (stage 3)

`on beta CMD` is a local program, like `rsh`: it SPAWNs CMD through
`proc@beta` and then **is** CMD's standard handles here:

- the far `swarm` makes two pipes on `beta` (its own `pipe` server) and
  gives their ends to the child as 0, 1 (and 2 to the same pipe as 1, or a
  third); the child is an ordinary local child of `swarm` on `beta`, its
  handles ordinary pipe handles (register 4): **nothing changes in it**;
- `on` copies its own stdin to the far pipe and the far pipe to its stdout
  (remote READ / WRITE through its binding), then WAITs for the far pid
  through `proc@beta` and exits with its status;
- Ctrl-C: `on` catches the interrupt (CATCH) and sends SIGNAL to the far
  pid; a KILL of `on` (or its end) sends GONE, and `beta`'s `swarm` kills
  the children it started for that principal.

Pipelines then need nothing more: `ls | on beta wc | on gamma sort` is a
local pipeline of three local processes, two of which are `on`. The data
goes alpha → beta → alpha → gamma → alpha; a direct beta → gamma pipe
(`on beta ls \| on gamma sort` written as one remote pipeline) is a later
optimisation, where `on` hands the far pipe's descriptor to gamma's
`swarm` as a "remote handle" (2.10).

Program images: CMD is found on `beta`'s disk. `on -c beta ./prog` copies
the local image first (WRITEALL to a scratch file on `beta`, stage 2),
for a program that exists only here.

### 2.7 Failure

- **A machine vanishes mid-call.** TCP alone would notice after 8
  retransmissions, half a minute (1.7). `swarm` keeps its own liveness:
  PING to each peer with calls out every second, gone after 3 s without a
  frame. Then every call out to that peer is answered **-8**, the
  connection is closed, and its bindings answer -8 until the peer comes
  back (`HELLO` again: a machine restarted keeps its LAN number and name,
  `doc/lan-proposal.md` 2.2, but its pids and handle ids are new, so old
  bindings stay dead: -1).
- **At most once.** `swarm` never retries a call. -8 after a CALL left
  means *not known*: a WRITE may have happened. Callers that care (a copy
  program) say so; idempotent ops (READ at an offset, STAT, QUERY with a
  cursor) can be retried by the caller. This is Sprite's and Amoeba's RPC
  rule.
- **No per-call deadline.** Many calls wait legitimately for ever (a READ
  of a pipe, WAIT for a child, a `ws` EVENT). Only the peer's liveness
  ends them. (`sys_msg` waits with no timeout, `sys.s:300`; a client-side
  timeout would leave its buffer out with nobody to return it, which the
  kernel's model forbids: the server answers, always.)
- **The far server ends** while a relayed call is queued at it: it comes
  back -1 to the far `swarm` (1.1), which sends it back as such.
- **`swarm` itself ends**: its queued and parked requests go back -1 (the
  kernel's rule); the far `swarm`s see the connection close and drop that
  machine's principals (GONE for every one).
- **The caller dies** while its call is out: `proc` sends `swarm`
  CLEANUP (`swarm` is added to the servers `proc` tells); `swarm` sends
  GONE, the far `swarm` closes the principal's handles and kills its
  children; the reply, when it comes, is dropped (the caller's buffer is
  revoked: `srv_guard`).

### 2.8 Latency and throughput

A remote call is, on each machine, the client's message to `swarm`, then
`swarm`'s WRITE to `net` and READs from it, and on the far side `net` →
`swarm` → the server and back: about **six local messages and a TCP round
trip** where a local call is one message. At ~35,000 cycles a message on
the RTL (1.1) that is a quarter of a million cycles before the network; in
the emulator, tens of microseconds each. Step 1 measures it (`swarm` prints
round trips) rather than guessing.

Throughput is bounded by `net`'s **1 KiB window** (1.7): a 4 KiB call is
four segments, each waiting for its ACK, so a full message costs about four
round trips, and a 200 KiB image two hundred. Three remedies, in order of
cost:

1. measure first: on the emulator's loopback switch a round trip is short;
2. `net` lets one socket have a larger ring in its **arena** (its D-LS is
   full, 1.7): an op that gives a socket, say, 16 KiB windows, for
   `swarm`'s connections only;
3. `swarm` over **UDP** with its own reliability, as Sprite's and
   Amoeba's RPC did: a call is a request datagram train and the reply is
   its acknowledgement; 1472-byte datagrams, three to a full message. More
   code in `swarm`, no change to `net`.

Decided (decision 3): TCP and 1 for stages 1 and 2, then 2 as plan step 5,
which also raises the socket budget; 3 only if that is not enough.

`swarm`'s own D-LS budget (40 KiB, as every program's) holds its tables:
peers (60), bindings (per pid, 16 each), relayed calls out; its message
buffers for the far side's calls (one per call it makes at once: a pool of
eight, in its arena) bound how many far calls a machine serves at once; a
ninth waits in the far `swarm`'s queue.

### 2.9 Trust

- **What a server trusts today**: word 40, stamped by its own core's
  dispatcher (1.1). On `beta`, a relayed call is stamped with
  **`swarm`'s pid**: every remote principal looks like one local process.
  So handle ownership, socket ownership and `proc`'s "may kill" all see
  `swarm`. `swarm` must therefore keep, per remote principal, the handles
  and children it made for it, and refuse a call that names a handle or pid
  that is not that principal's (an id is a number: a remote program could
  guess another's).
- **A remote principal** is (machine, pid): the machine as the switch
  vouches for it (an address on one switch is a member, `strata-switch.c:492`,
  and its name is the switch's), the pid as that machine's `swarm` stamps
  it. That is as strong as the switch, and no stronger: across the
  Internet (a trunk, a room, `doc/lan-proposal.md` 2.6) packets are not
  encrypted and a switch with a token is the only gate. Decided (decision 4): the switch alone for now; a
  shared secret per LAN (`/etc/swarm`, tagged `etc`), with which `HELLO`
  is a challenge and answer (SipHash or HMAC-SHA-1, which `common/wskey.h`
  already has on the host side; the guest needs a small one), before a swarm crosses a switch you do not
  run (plan step 6). Encryption: not planned.
- **Export policy.** By default `swarm` exports **nothing**; the LANs `make lan` and
  `make wlan` set up get a default file (decision 5). `/etc/exports`
  (tagged `etc`) lists `SERVER MACHINES [ro]`, e.g. `fs * ro`,
  `tty alpha`, `proc alpha` (spawn and kill only of the principal's own
  children). `swarm` checks each call against it, and against a fixed
  list of ops never exported whatever the file says: dev's HALT,
  GRANT_FB, GETNET and the device grants; proc's REGISTER, MORE, LESS,
  SCHED set, GUEST*; fs's writes under `ro`; anything the spec marks
  `from = "proc only"` or the like. A spec field (`export = "never"`)
  makes that list part of `os/spec/`, so a new op has to say.
- **Servers that trust a core**, not a pid (`db` trusts requests from
  `fs`'s core, `doc/strataos.md:526-528`): `swarm` runs on a core of its
  own, never `fs`'s, so it cannot be mistaken for `fs`.

### 2.10 The swarm: shared cores and one namespace (stage 4)

- **Membership.** Each `swarm` says HELLO by UDP broadcast to 10.0.0.255
  port 5640 at start and every 10 s (the switch passes broadcasts to the
  room, 1.7), and keeps the peers it hears: name, address, cores, free
  cores (from `proc` CORES, `doc/strataos.md:1090`: a core with no
  runnable process). No central server.
- **Placement.** `on any CMD` picks the machine with the most free cores
  (ties: the one with the shortest round trip; the local machine counts);
  `on -n 4 CMD` asks for a machine with 4 free contiguous cores (a
  multi-threaded process; SPAWN's thread count). `swarm` keeps a load
  estimate per peer from PONGs (each carries the free cores) and charges a
  placement against it until the next one, so ten `on any` in a row spread.
- **Fan-out.** `each CMD`: CMD on every machine, outputs labelled by
  machine; `split N CMD < list`: lines of stdin dealt to N `on any CMD`s
  (a `xargs -P` for the swarm). This is the "execution swarm": work units
  are processes, their data is their stdin and stdout, the machines' disks
  stay theirs.
- **`ps` of the swarm**: `swarm ps` asks every peer's `proc` PS.
- **One namespace.** `/net/beta/...` in any path: `fs` sees a path under
  `/net/MACHINE/` and **forwards** the request to `swarm` (the mechanism
  `fs` uses for `db`, 1.1), with the path's rest; `swarm` answers the
  program itself. Handle ids `swarm` gives out have bit 31 set, so `fs`
  forwards READ, WRITE and CLOSE of such an id too. Every program then
  works across machines with no register and no binding:
  `cp /net/beta/etc/motd .`, `vi /net/gamma/notes`, `nav /net`. (`/net`
  is a tag path in StrataOS's tag file system, where a file carries tags;
  `fs` treats the tag `net` followed by a machine's name as the remote
  case before the tag lookup, and `ls /net` lists the peers.)
- **Remote handles** (later): a descriptor that names `swarm`, so a far
  child's stdout can be a pipe on a third machine, and a pipeline's data
  goes machine to machine directly.

What stays out: **process migration** (Sprite's). A running StrataOS
process is its arena plus what is in the Local Stores of its core (its
D-LS data, its I-LS code cache) plus capabilities the kernel holds for it;
the capabilities cannot be moved, and the far machine's arena would have
to be at the same address for the program's pointers. Remote spawn is the
unit of placement.

### 2.11 Prior art, and where StrataOS differs

- **QNX Qnet.** The closest: QNX's send/receive/reply over the network,
  through a network manager (`lsm-qnet`) that the kernel hands remote
  messages to; nodes appear as `/net/NODE`, and a `ConnectAttach` names a
  node. QNX messages are *copied* (scatter/gather), so the network manager
  only moves bytes; StrataOS lends a buffer, and lent memory is the hard
  part (stage 2). QNX passes no capabilities with messages (only file
  descriptors, as connection ids), which is the rule here too: capabilities
  never cross, only ids that `swarm` maps.
- **Plan 9: 9P, `import`, `cpu`.** Every server is a file server speaking
  one protocol; a process's namespace is its own, so `import` mounts a
  remote server and `cpu` runs a shell elsewhere with the terminal's
  namespace mounted back as `/mnt/term`. StrataOS servers speak their own
  ops, not one protocol: `os/spec/` is what makes them uniform enough to
  proxy. Binding 0 with c2 rebound (2.2) is `import` for `fs`; `on` is a
  small `cpu` (the far side gets pipes, not the near side's namespace).
- **Amoeba.** Capabilities are 128-bit numbers (server port, object,
  rights, check field) that work across the network *because they are
  data*; a processor pool runs work wherever there is room. StrataOS
  capabilities are hardware-tagged registers and cannot be sent as data:
  across machines they become `swarm`-held ids (an Amoeba-like capability
  in software, checked by `swarm`), and the processor pool is stage 4.
  Amoeba's RPC (at-most-once, reply as acknowledgement) is 2.7's rule and
  2.8's option 3.
- **Sprite.** A single file namespace across machines, transparent
  process migration with a home node that forwards some calls, and a
  kernel RPC. The namespace is stage 4; migration is out (2.10), because a
  StrataOS process lives partly in its core's Local Stores and in
  capabilities.

Where StrataOS differs, together: **capability hardware** (nothing that
names memory or a device can leave the machine; endpoints carry no badge,
so identity is the stamped pid and a binding number), **Local Stores**
(every server, `swarm` included, works in a 40 KiB D-LS and moves lent
memory through it in 4 KiB pieces; buffers live in the arena), and **far
memory** (arenas are far memory, lent as capabilities; a copy across the
network is one more, slower, tier of it).

### 2.12 Later: remote memory as a far-memory tier

Not proposed now; noted because the pieces exist. A program with its own
trap handler can already hand the kernel a missed far address (`svc`
PAGE, `doc/strataos.md:948`), and `proc` MORE gives far memory beyond the
arena. A far-memory tier *over the network* would be an arena whose pages
live on another machine and are fetched by `swarm` on a miss: Amoeba's and
the distributed shared memory systems' idea, with StrataOS's explicit
transfers (`tget` / `tput`) as the natural granule. It needs stages 1 and 2
first, and a reason (a program larger than one machine's memory).

## 3. Plan

Each step ends with its tests passing (`make test-mid`, then the step's
own test) and lands on its own. Every test runs machines on a switch
(`tools/lan.sh`'s way: a switch of its own on a port of the test's range,
copied disks, `mktemp -d`), and goes into `tools/tests.sh` as one line.

0. **Servers for any program** (2.0). SPAWN mode bit 2 and the shell's
   `-s`; the index in the registry, in LOOKUP's reply, in `sys_epix` and
   in handle descriptors; word 48 (and 56) written by `sys_msg` and
   `sys_msga`; the C runtime (`lang/cc/lib/rt.s`) and the Forth's `(msg)`
   likewise; 32 names, the reserved ones; `os/progs/greetd.s`;
   `os/spec/proc.toml` (SPAWN's bit, LOOKUP's data[0], REGISTER's -5).
   *Test `serve`* (mid): `greetd -s &` registers "hello", a client looks
   it up and calls it, a READ through a handle it gave works, a second user
   server goes on another core, REGISTER "fs" by a user server is refused
   -5, the name is free again after `kill`, a program uses `net` (ping) and
   then the user server (looked up again) in turn. `make test` whole: word
   48 is written by every call now.
1. **`swarm`, data only.** `os/servers/swarm.s` (on `os/lib/srv.s`), made
   server index 1 on `net`'s core (2.1); REGISTER "swarm"; LOOKUP of
   `NAME@MACHINE` in `proc` (2.2), BIND, binding 0 and SPAWN's bit for
   it; word 56 cleared by `sys_msg`; the wire (2.3) over TCP; liveness and
   -8 (2.7); CLEANUP and CANCEL relayed; `/etc/exports` with the fixed
   never-list (2.9), and the default file of decision 5 written by
   `tools/lan.sh` and `tools/strata-wlan.c` into each machine's disk copy;
   `at`, `rwrite`, `swarm` (2.4). `os/spec/swarm.toml`.
   *Test `swarm`* (mid): three emulators: `at beta ls /`, `at beta cat
   /etc/motd` with the same bytes as on beta, a listing in parts (QUERY's
   cursor), `rwrite tty@gamma` appears on gamma's console, a write refused
   under `ro`, an unexported server refused (-5), beta killed mid-`cat`
   (`at beta cat` of a large file): the reader gets -8 within 4 s and
   alpha's shell is fine, beta back: a new `at beta` works. The round
   trip printed by `swarm` goes into `HANDOFF.md`.
2. **Attachments.** The `lend` fields in every spec file (2.5);
   `osspec.py` requires them and writes the table; `swarm` copies in and
   out through its scratch arena. *Test `swarm-lend`* (mid): `at beta`
   running a program from beta's disk (LOADIMG out), READALL and WRITEALL
   of a 100 KiB file with the same checksum both sides, a lend larger
   than the scratch arena refused -6, MORE through a binding refused -5.
   `web-os` fails on an attachment without `lend`.
   Checked by hand in `make wlan`: a `ws` client on beta drawing in
   alpha's window (DAMAGE in).
3. **`on`.** Remote SPAWN with pipes on the far side, the pump, WAIT and
   the status, SIGNAL on Ctrl-C, GONE on kill (2.6); `on -c`. *Test
   `swarm-on`* (mid): `on beta echo hi`, `on beta cat < local-file` with
   the bytes back, `ls / | on beta wc | on gamma cat`, an exit status
   carried, Ctrl-C of `on beta sleep 100` ends the far process (beta's
   `ps`), killing `on` ends it too, beta vanishing ends `on` with -8.
   *Test `swarm-rtl`* (full): `on` from the RTL machine to an emulator.
4. **The swarm.** Broadcast membership, free cores in PONG, `on any`,
   `on -n`, `each`, `split`, `swarm ps` (2.10). Then `/net/MACHINE/` in
   `fs` by forwarding. *Test `swarm-pool`* (full, several minutes): four
   machines, `split 4 work < 16 lines` spreads over all four (each
   machine's count of runs, from its log), `each hostname`, `cat
   /net/beta/etc/motd`, `cp` both ways, `ls /net`.
5. **Throughput** (decision 3): `net`'s socket buffers moved from its
   D-LS to its arena, `NSOCK` 16, and an op that gives a socket 16 KiB
   windows, used by `swarm` for its connections. *Test*: step 2's 100 KiB
   copy under a time bound set from step 1's measurement; `test-net` and
   `lan` unchanged. The UDP transport only if this is not enough.
   (Step 5 can come before step 3 or 4 if the numbers of steps 1 and 2
   say so.)
6. **Trust** (decision 4), with the LAN proposal's trunks and rooms: the
   secret in `/etc/swarm` and the challenge in HELLO; a peer without it is
   refused. *Test `swarm-secret`* (mid): two machines with the secret call
   each other, a third without it is refused at HELLO.
7. **Documents.** `doc/strataos.md` (a section 2.14 on `swarm`; word 56;
   REGISTER's note), the manual, `os/spec/README.md` (the `lend` and
   `export` fields), `HANDOFF.md`, `ROADMAP.md`.

Touched: `os/servers/swarm.s` (new), `os/servers/proc.s` (step 0's SPAWN
bit, index and 32 names; LOOKUP with `@`, SPAWN of `swarm`, the binding
bit, CLEANUP to `swarm`), `os/servers/fs.s` (step 4's forwarding),
`os/lib/sys.s` (words 48 and 56, `sys_epix`, `sys_msgb`), `os/progs/sh.s`
(`-s`), `lang/cc/lib/rt.s` and the Forth's `(msg)` (word 48), `os/progs/`
(`greetd`, `at`, `rwrite`, `on`, `each`, `split`), `tools/lan.sh` and
`tools/strata-wlan.c` (the exports file, decision 5), `os/spec/` (every file, step 2),
`tools/osspec.py`, `tools/tests.sh`, tests. Perhaps `os/servers/net.s`
(step 5). Not touched: the kernel, the RTL, the ISA, the switch.

## 4. Decisions (all taken 2026-11-28)

1. **REGISTER for any process.** *Decided 2026-11-28: yes* (2.0, step 0):
   any program can be started as a server at index 1..3 of a shared core,
   and the registry grows to 32 names with the system's reserved.
2. **The register for a remote endpoint.** *Decided 2026-11-28:* `swarm`
   as server index 1 on `net`'s core, sharing c6, with the index in the
   handle descriptor (2.2); `fs`'s forwarding for files (stage 4).
3. **The transport** (2.8). Choices: (a) TCP through `net` as it is (1 KiB
   window, 8 sockets); (b) TCP with `net`'s socket buffers moved from its
   D-LS to its arena, which gives both larger windows (16 KiB for
   `swarm`'s sockets, an op to ask for it) and more sockets (`NSOCK` 16),
   and frees `net`'s D-LS; (c) `swarm`'s own RPC over UDP, the reply as
      the acknowledgement. *Decided 2026-11-28:* (a) for steps 1 and 2,
   with the round trip and a 100 KiB copy measured; then (b) as step 5 (one change
   to `net` that fixes throughput and the socket budget together, and that
   every TCP program gains from); (c) only if (b) still leaves calls slow,
   since it duplicates retransmission that `net` already has.
4. **Trust across switches.** Choices: (a) the switch is the only gate:
   whoever is a member of the LAN may call what is exported; enough while
   every machine runs on your own computer (`make lan`, `make wlan`, one
   page's machines). (b) A shared secret per LAN (`/etc/swarm`): HELLO
   becomes a challenge and answer (HMAC), so a stranger who joins a room
   or a trunk cannot call your servers; traffic is still readable, and
   whoever runs the switch could still alter it. (c) Every frame encrypted
   and authenticated with a key from that secret (ChaCha20-Poly1305 in
   Strata assembly): contents private even from the switch; costs code in
   `swarm` and cycles on every call. *Decided 2026-11-28:* (a) now; (b)
   with the LAN proposal's step 5 (trunks and rooms), before a swarm
   crosses a switch you do not run (plan step 6); (c) not planned.
5. **Default exports.** *Decided 2026-11-28:* an installed StrataOS exports nothing
   (no `/etc/exports`: every remote call -5). The LANs the tree sets up on
   your own computer get a working file: `make lan` and `make wlan` write
   into each machine's disk copy `fs * ro`, `tty *`, `proc *` (spawn, wait,
   signal and kill of the caller's own remote children only), so `at`,
   `rwrite` and `on` work at once; writing another machine's files stays
   off until a line `fs * rw` is added. The play page's in-page machines
   get the same file; a LAN joined through a remote switch or a room does
   not (its machines keep what their own disks say).
