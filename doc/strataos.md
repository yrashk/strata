# StrataOS 0.1 and the timer / framebuffer devices: design

This is the design specification of the machine's devices and of StrataOS
0.1, the first release. It describes what was built: where the
implementation departed from the original design, this document has been
brought in line with it. Every number here is normative: the emulator, the
RTL, the firmware, the kernel, the programs and the manual all follow it.
When the code and this document disagree, fix one of them; do not leave
them apart.

## 1. Machine

### 1.1 Cores

- The emulator supports up to 15 cores (`MAXCORES 15`; 15 cores + the block
  device = 16 inbox senders, the width of `cpoll`/`tany` masks).
- `NCORES` in the Makefile defaults to **8** (examples, tests, RTL build).
- `make boot` / `make boot-demo` boot the emulator with **12** cores;
  `make boot-rtl*` use the RTL build (`NCORES`, 8).

### 1.2 Device space map (SP_DEV)

| Window | Device | Ports |
|---|---|---|
| 0x0000 | console | 0x00 output, 0x08 input, 0x10 break, 0x18 release (unchanged) |
| 0x1000 | platform table | read-only (unchanged) |
| 0x2000 | block device 0 | unchanged |
| 0x3000 | **timer** | 0x00 NOW, 0x08 FREQ, 0x10 DEADLINE, 0x18 WAIT, 0x20 EPOCH, 0x28 ZONE |
| 0x4000 | **framebuffer controller** | 0x00 PRESENT, 0x08 VSYNC |
| 0x4100 | **pointer** | 0x00 EVENT, 0x08 STATE |
| 0x4200 | **network interface** | 0x00 TX, 0x08 RX, 0x10 STATUS, 0x18 CANCEL |
| 0x4300 | sound (optional) | 0x00 PCM, 0x08 RATE, 0x10 STATUS |
| 0x4400 | **written-page map** | 0x000..0x7F8: a word per 256 KiB granule of T3 |

`DEV_SPACE_LEN` becomes 0x5000.

Device registers are 8 bytes wide, little endian, at 8-byte-aligned ports.
Device transfers move one byte per beat to consecutive ports, so an 8-byte
register is read or written by an 8-byte transfer at its port. A multi-byte
register value is **latched when its byte 0 is read** (no tearing) and a
written value **takes effect when its byte 7 is written**.

**Console input (changed behaviour, same port).** A read of the input port
waits until a byte is available, without blocking the rest of the machine:
other cores keep running, the timer keeps counting, the window keeps
refreshing. In the emulator it is a pending device read like the break port
(satisfied from an input queue fed by the `-i` file, the terminal, or the
window's keyboard); in the RTL it is answered retry and waits, parked, until
the device sees a byte. At the end of a
`-i` file the port returns 0x04 forever, as now.

**Device reads that wait** (console input, the break port, timer WAIT,
VSYNC, the pointer's EVENT, the network's RX) follow three rules, the same on the emulator and the RTL (conformance
tests `brkrel`, `pendxfer`, `haltdrain`):
- **One release completes every break read.** A write to the release port
  (0x18) completes, with 0, every break read waiting at that moment, on
  every core. A break read issued after the release waits for the next
  Ctrl-C or release; a release with no break read waiting does nothing. A
  core has at most one break read in flight. The release also completes
  every console input read waiting for its first byte (its bytes read 0;
  no input is taken), so a core waiting for a key can be stopped too
  (conformance test `inrel`).
- **Transfers are ordered after an in-flight device read.** A transfer
  (`tget`, `tput`, core-control `tput`; not `tgetx`, which writes the I-LS)
  whose D-LS range overlaps the destination of a device read still in
  flight on the same core waits at issue until that read completes, as
  loads and stores do. With CCR.PTRAP set it traps `pend` instead (tval =
  its D-LS address).
- **Halt drains.** `halt` (also in user mode, before it traps to the
  supervisor) waits until every transfer of the core has completed, device
  reads included. Software must not halt a core with a read that may never
  complete (a break read: write the release port first).

#### Timer (0x3000)

- **NOW** (0x3000, read): ticks since power-on. **1 tick = 1 µs.**
- **FREQ** (0x3008, read): 1000000.
- **DEADLINE** (0x3010, read/write): an absolute tick count. Reset value 0.
- **WAIT** (0x3018, read): completes when NOW ≥ DEADLINE and returns NOW
  (latched at completion). Until then it is pending (emulator) / retried
  (RTL), like the break port. Writing DEADLINE re-evaluates pending waits;
  writing 0 completes them at once. Several cores may wait at once; each
  sees the single DEADLINE.
- **EPOCH** (0x3020, read): the wall-clock time when NOW was 0, in µs
  since 1970-01-01 00:00 UTC; 0 when the machine does not know the time.
- **ZONE** (0x3028, read): the local time zone, local time minus UTC in
  seconds (signed). Local time = EPOCH + NOW + ZONE × 10⁶ µs. Both are
  fixed for the run: from the host's clock and zone under `-T real`, 0 and
  0 under `-T virtual`; `STRATA_EPOCH=SECONDS[,ZONE]` in the environment sets
  them in either mode (the conformance suite does). The RTL outside
  simulation reads 0 for both.

Time base:
- Emulator: `-T real` (default) = host wall-clock µs since start;
  `-T virtual` = executed machine rounds / 100 (a nominal 100 MHz machine
  where a round is every core doing one step). Tests that compare traces or
  outputs use `-T virtual`.
- RTL: a 64-bit counter of clock cycles / `CLK_MHZ` (parameter, default
  100). Under `SIMULATION`, the harness flag `-T real` (default) makes NOW
  come from the host clock through a DPI call (`sim_time_us`), `-T virtual`
  uses the cycle counter.

#### Framebuffer

- **System memory (T3) grows to 64 MiB** (`T3_BYTES` 0x4000000). The
  framebuffer is a fixed **16 MiB window at 0x3000000..0x4000000** of it
  (the top quarter); the display scans out the first height × stride bytes
  of the window. The boot load area stays at 0xF00000..0x1000000.
- Geometry is a property of the machine, reported by the platform table
  (software must not hard-code it): **default 1280 × 800**, 4 bytes per
  pixel, stride = width × 4, format XRGB8888 (bytes in memory: B, G, R,
  unused). Both simulators take **`-r WxH`** (width a multiple of 8, from
  320 × 200 up to 2560 × 1600, which still fits the window).
- **Scanout is live**, as on real framebuffer hardware: the display
  continuously shows what is in the region's memory, so a write into it
  becomes visible at the next refresh without anything else. (Software that
  must not show a half-drawn frame draws off-screen and copies.)
- **PRESENT** (0x4000, write): "this frame is complete". The display is
  refreshed at once, and this is the frame the simulators' `-F` captures
  (see 1.4). The written value is ignored.
- **VSYNC** (0x4008, read): completes at the next display refresh (every
  16667 ticks, i.e. 60 Hz of timer time) and returns the frame number.
- On FPGA there is no video output (yet): PRESENT does nothing, VSYNC still
  paces at 60 Hz of timer time.

#### Pointer (0x4100)

A mouse (or touchpad) with three buttons and a wheel, over the display.

- **EVENT** (0x4100, read): completes with the next queued event (waiting,
  like the other device reads, while none is queued), 8 bytes: u16 x, u16
  y (framebuffer pixels), u8 buttons (bit 0 left, 1 right, 2 middle), s8
  wheel y (> 0: away from the user), s8 wheel x (> 0: right), u8 kind (1
  move, 2 button, 3 wheel, 4 enter, 5 leave). Every event carries the
  position and buttons as they were. **A write** to EVENT (any value)
  completes every EVENT read waiting at that moment, on every core, with 0
  (kind 0: no event), the release rule of the break port.
- **STATE** (0x4108, read): u16 x, u16 y, u8 buttons, u8 events queued,
  u8 0, u8 bit 0 = the pointer is over the display. Reading it changes
  nothing.
- The device queues 16 events. Consecutive moves become one (the last
  position), consecutive wheel turns at the same place add up, and when the
  queue is full the oldest move makes room: button and wheel events are not
  dropped for moves. The first move of a pointer that was not over the
  display is an enter.
- The simulators feed it from the window's mouse (the host cursor is
  hidden once software has read the device), the play page from the
  canvas, and tests from a script (`-P file`, both simulators: one event
  per line, `WHEN move X Y | down B | up B | wheel DY [DX] | enter |
  leave`, WHEN = a step count on the emulator, a cycle count on the RTL,
  or `kN` = once N bytes of console input have been taken). On FPGA there
  is no pointer yet: STATE reads 0 and EVENT waits for a release.

#### Network interface (0x4200)

A network interface that carries raw **IPv4 packets**: no link-layer
framing, no hardware addresses (so no ARP). It is a stream device like the
console, with one waiting read:

- **TX** (0x4200, write): **one transfer is one packet**: the bytes of a
  `tput` that starts at TX are sent as one packet when the transfer ends.
  A transfer longer than the MTU (1500 bytes, the platform entry's info) is
  dropped and counted.
- **RX** (0x4208, read): waits, like the other device reads, until a packet
  is queued, then completes with it: byte i of the transfer is byte i of
  the packet, bytes past the packet's end are zero, and the packet leaves
  the queue (a part of it past the transfer's length is lost). Software
  reads the IPv4 header's total length. Oldest read first.
- **STATUS** (0x4210, read, latched at byte 0): u16 length of the next
  queued packet (0: none), u8 packets queued, u8 flags: bit 0 = link up,
  bit 1 = the far end is a user-mode NAT (the guest should be 10.0.2.15),
  bits 2..7 = a host number the link suggests (n: 10.0.0.n; 0 = none: a
  switch's LAN sets it, below), u32 packets dropped (queue full, or too long
  to send).
- **CANCEL** (0x4218, write, any value): completes every RX read waiting at
  that moment, on every core, with zeros, and takes no packet (the release
  rule of the break port). The kernel writes it when halting.
- The device queues 16 received packets; one that finds the queue full is
  dropped and counted.
- What is on the other end is the simulators' `-N MODE` (both simulators,
  host side in `common/net.h`): `none` (the default: no link, packets sent
  are dropped, nothing arrives), `loop` (every packet sent is received back
  at once: deterministic, used by the conformance test `net`), `peer` (a
  built-in test host at every address but the sender's own and
  192.0.2.0/24, where nothing answers: it answers ICMP echo requests,
  echoes UDP datagrams sent to port 7, and answers DNS queries for its
  names: `peer.test` = 10.0.0.2, `two.test` = 10.0.0.2 and 10.0.0.3,
  `www.peer.test` = a CNAME for `peer.test`, any other `*.test`: no such
  name; other names are looked up for real through the NAT's UDP, or with
  `peer,nodns` do not exist either: fully deterministic, the tests use
  it), `nat[,fwd=HOSTPORT:GUESTPORT]...` (the real network through a
  user-mode NAT, below), or `udp:LPORT:HOST:RPORT` (a cable to another
  simulator: one packet per host UDP datagram, sent from LPORT to
  HOST:RPORT, received only from that peer; two instances with mirrored
  ports are two machines on one link), or
  `lan[:HOST[:PORT]][,name=N][,ip=N][,room=R][,token=T][,nostart]` (a
  member of a switch, `tools/strata-switch.c`, default 127.0.0.1:8766: any
  number of machines, simulators and browser pages, on one link; the switch
  gives each a host number n, which STATUS suggests, so the machine is
  10.0.0.n, and answers `NAME.lan` names; with no switch at a loopback
  address the simulator starts one. The switch's header has its protocol and
  rules; `doc/lan-proposal.md` the design; `make lan` and `make wlan` start
  several machines). None needs privileges. On FPGA
  there is no PHY yet: TX is dropped, RX waits for a CANCEL, STATUS reads
  0. The browser's modes are in 2.10.
- **The user-mode NAT** (`-N nat`, `common/netnat.h`, written from scratch:
  no libslirp; nothing blocks, its sockets are polled with the rest of the
  host's input). The guest is 10.0.2.15; 10.0.2.2 is the gateway and the
  host itself (a connection to 10.0.2.2:P reaches 127.0.0.1:P; it answers
  pings itself); 10.0.2.3 is DNS (UDP to port 53 there goes to 8.8.8.8, or
  1.1.1.1 when 8.8.8.8 left the previous query unanswered); every other
  address is the real one. UDP: one host socket per guest flow (32 flows,
  idle ones closed after 60 s, DNS after 10 s), replies wrapped back as
  datagrams. TCP is terminated on the host (16 connections): a guest SYN
  starts a non-blocking `connect()`, answered with SYN-ACK when it
  succeeds and RST when it fails; bytes are relayed both ways with the
  NAT's own sequence numbers, the host's data kept (64 KiB per connection)
  until the guest acknowledges it and sent again on a timer (300 ms,
  doubling to 4 s, 10 times, then RST), within the guest's window and
  MSS, and only while the device's queue has room; the guest's data goes
  to the socket in order (what it does not take is not acknowledged); FIN
  both ways is `shutdown()`, RST both ways. ICMP echo goes through an
  unprivileged ICMP datagram socket (macOS; Linux when
  `net.ipv4.ping_group_range` allows it); where there is none, pings to
  the Internet are dropped (a message says so). `fwd=HOSTPORT:GUESTPORT`
  (repeatable) listens on 127.0.0.1:HOSTPORT; each connection there becomes
  a guest connection from 10.0.2.2:<ephemeral> to GUESTPORT; a busy port is
  reported and skipped. `make boot` uses `-N nat,fwd=8080:80,fwd=8000:8000`
  (`BOOT_NET`), so a web server in the guest is http://localhost:8080/.

#### Sound (0x4300)

A PCM output: a queue of mono, signed 16-bit samples that the device plays
at a set rate. It is **optional**: a machine that has it lists it in the
platform table (type 9, a tenth entry), and software asks `dev` for it
(GETSND) and goes without when the answer is -1. The emulator has it with
`-a` or `-A FILE` and the play page always; the RTL does not (the sessions
that compare the two machines run without it).

- **PCM** (0x4300, write): a transfer's bytes are samples, low byte first,
  appended to the queue (16384 samples). What does not fit is dropped and
  counted.
- **RATE** (0x4308, read / write): samples per second, 8000..48000
  (clamped); 11025 at power-on.
- **STATUS** (0x4310, read): u32 samples queued and not yet played, u32
  samples dropped since power-on.
- The queue empties at RATE in timer time; an empty queue is silence.
  Software paces itself with STATUS: it keeps a fraction of a second queued
  (so a slow frame leaves no gap) and never fills the queue. Several
  programs may write: their samples are queued in the order they arrive.
- `strata-emu -a`: the samples go to the host's audio (SDL, opened at
  RATE) unless `-g none`. `-A FILE` also writes everything played from the
  first sample on, silences included, to FILE as a WAV at exit
  (deterministic with `-T virtual`). In the browser the worker posts the
  samples to the page, which schedules them with WebAudio (after the first
  key or click: browsers do not let a page sound before).

#### Written-page map (0x4400)

One bit per 4 KiB page of T3 (16,384 bits, 2 KiB), set by every write to
the page: a transfer, a far atomic, the block device's DMA. At power-on
every bit is set (a page may hold anything). It lets the kernel zero only
the pages of an arena written since it last zeroed them (2.2). Both
machines have it and list it in the platform table (type 10); in the RTL
`strata_top` sees every T3 write on the far bus (a burst's write beats, an
atomic) and `strata_dev` keeps the bits, one word per 256 KiB granule of
the T3 it is built with. `strata-emu --no-pmap` is a machine without it
(the kernel then zeroes everything, as before; `tools/test-isolate.sh`
runs it so). Conformance test `pmap`.

- **Word n** (0x4400 + 8 n, n = 0..255): the bits of T3's granule n, bit i
  for page 64 n + i. A read gives them (latched at byte 0); a write clears
  the bits written as 1 (when byte 7 is written) and leaves the others.

### 1.3 Platform table

Five new entry types; `PLAT_ENTRIES` grows by five (to 10, 352 bytes). A
machine with the sound device has an eleventh entry (384 bytes); one
without the written-page map (`--no-pmap`) lacks the tenth.

| Type | Name | space | base | size | info |
|---|---|---|---|---|---|
| 5 | PT_FB | SP_T3 (3) | 0x3000000 | 0x1000000 | width \| height<<16 \| stride<<32 \| format<<48 (format 1 = XRGB8888) |
| 6 | PT_TIMER | SP_DEV (4) | 0x3000 | 0x20 | ticks per second (1000000) |
| 7 | PT_POINTER | SP_DEV (4) | 0x4100 | 0x10 | buttons (bits 0..7: left, right, middle) \| wheels << 8 (bit 8 y, bit 9 x): 0x0307 |
| 8 | PT_NET | SP_DEV (4) | 0x4200 | 0x20 | the MTU (1500) |
| 9 | PT_SOUND | SP_DEV (4) | 0x4300 | 0x18 | samples the queue holds (16384); only on a machine that has the device |
| 10 | PT_PMAP | SP_DEV (4) | 0x4400 | 0x800 | the page size (4096) |

All have node = 0xffff (nothing to `cgive` to). The framebuffer
controller's ports are at the fixed device address 0x4000.

The header's u16 fields at 20..27: CTAB (save-table entries), NXMAP
(overlay map entries), the D-LS and the I-LS size in KiB (0 in an older
table: 64, 16, 64, 64); 28..31 reserved.

### 1.4 Graphics mode and the keyboard (emulator and RTL simulator)

- Both `strata-emu` and `strata-rtl` open a **window** (SDL2) the first time
  software writes into the framebuffer window of system memory (any `tput`,
  `tamo` or block-device read landing in 0x3000000..0x4000000) or writes
  PRESENT, whichever comes first. Before that they are plain terminal
  programs.
- `-g none`: never open a window (headless; PRESENT is still accepted).
- `-F frame.ppm`: at exit, write the frame as of the last PRESENT as a
  binary PPM (for tests and screenshots); writes after it do not change the
  file.
- `-z N`: window scale (default 1; 2 on a high-DPI display is fine).
- The window scans out the framebuffer memory live (height × stride bytes,
  geometry from `-r`): it is repainted from the current memory contents
  about 30–60 times per second of host wall-clock time (whatever `-T` says;
  only when something was written since the last repaint; `strata-rtl`
  reads back only the range written since then and repaints at most ~30 Hz,
  less often if that read-back is slow), on expose, and at once on PRESENT.
- `-H`: when every core has halted, keep the window open (showing the
  final memory contents) until it is closed.
- Closing the window ends the simulation (like every core halting).
- **Keyboard**: while the window has focus, keys are fed into the console
  input stream as a terminal would send them:
  - printable characters as themselves (with shift/caps applied);
  - Enter 0x0A, Backspace 0x7F, Tab 0x09, Escape 0x1B;
  - arrows ESC [ A/B/C/D (up, down, right, left); Home ESC [ H; End ESC [ F;
    Delete ESC [ 3 ~; Page Up/Down ESC [ 5 ~ / ESC [ 6 ~; Insert ESC [ 2 ~;
    F1..F10 ESC [ 11 ~ .. ESC [ 15 ~, ESC [ 17 ~ .. ESC [ 21 ~ (as xterm sends
    F5..F10; F1..F4 in that form too, which `nav` also takes as ESC O P..S);
  - Ctrl+letter = 1..26, **except Ctrl+C, which is the break key** (exactly
    like Ctrl-C at the terminal: it completes a pending break read);
  - Alt+key in the xterm modified-key forms: Alt+ a character is
    ESC [ 27 ; 3 ; *code* ~, *code* the character's code in decimal (Shift
    and Caps Lock are in the character: Alt+Shift+Q is 81, `Q`; Alt+Enter
    is 13); Alt+arrows ESC [ 1 ; 3 A/B/C/D, Alt+Home / End ESC [ 1 ; 3 H / F;
    Alt+Delete, Page Up / Down ESC [ 3 ; 3 ~, ESC [ 5 ; 3 ~, ESC [ 6 ; 3 ~.
    Not ESC followed by the key ("meta sends escape"): that is also what Esc
    and then the key sends, and the input is a byte stream, so a program
    could only tell them apart by time, and the bytes of one key can arrive
    apart under load. Nobody types these forms by hand, so the window server
    (2.8) takes only them as its Alt bindings, and Esc and then `p` is just
    Esc and `p`. (Ctrl+Alt+letter is Alt with the control character, codes
    1 to 26, except Ctrl+Alt+C, which is the break key.)
  The terminal keeps working as an input source at the same time (its Alt,
  from the host's terminal, is whatever that terminal sends).

### 1.5 ISA rules clarified by conformance

- **Capabilities are 8-byte aligned.** Every capability's base is a
  multiple of 8: `csplit` traps `capop` (tval = the offset register) unless
  the split offset is a multiple of 8, and nothing else makes a base (boot
  capabilities start at 0; `cjoin`, `crestrict`, `cshare`, `catomic`,
  `cdom` and `crevoke` keep a base; `cmkep` makes an endpoint, whose base is
  a node number). The rule is the same in every space: device ports are
  8-byte aligned (1.2) and transfers still address single device bytes by
  offset. Lengths need not be multiples of 8. So a transfer at offset `o`
  reaches exactly the bytes at base + `o` (conformance test `capalign`).
- The device-read rules of 1.2 (release completes every break read,
  transfers ordered after in-flight device reads, halt drains).

## 2. StrataOS 0.1: a microkernel with preemptive multitasking

The sources state the details: `os/spec/*.toml` (every message and `svc`
call, field by field, checked against the servers' dispatch code by the
test `web-os`; the site's server catalogue and the manual's tables are
made from them), the header of `os/kernel.s` (design
summary, memory maps, shared state), `os/kunits/ops.s` (the kernel's
operations), the headers of `os/servers/*.s` (each server's operations),
`os/lib/sys.s` (the program library) and `os/lib/srv.s` (the server
library). Chapter "StrataOS" of the manual describes the same system at
greater length.

### 2.0 ISA additions this needs

- **`svc`** (SYS group, imm16 = 2; the encoding `isync` used to have): in
  user mode it traps to the **supervisor** with cause **14 `svc`**, `epc` =
  the address of the `svc` (the handler returns with `epc + 4`). It never
  goes to a user trap handler. In supervisor mode it is illegal (cause 1).
  This is a process's explicit "kernel, act for me now" (block, yield,
  receive).
- **No inbox access from user mode.** In user mode, `ctake` (any or named
  sender), `cpoll`, and `tany` with bit 16 set always trap with cause 11
  `priv`, and `crecv` through an endpoint traps `capinv` unless the endpoint
  has R (the kernel never gives user processes receive rights). The core's
  inbox belongs to the core's kernel, which **emulates** these instructions
  for the process (trap-and-emulate), so programs written for bare metal
  run unchanged. `cgive` from user mode stays a plain instruction (through
  the `corebase`/`corecount` window).
- Unchanged and relied on: a core-control stop that arrives while the core
  is in supervisor mode stays pending (`ipend`) and is taken on the next
  return to user mode.
- Unchanged and relied on: the revocation instructions (`cdom`, `crevoke`,
  `cundom`) are privileged. Only the kernel makes memory revocable; a
  server cannot make memory it hands out revocable on its own (this
  shapes the window server's surfaces, 2.8). Revocation works by address
  (256 KiB granules, a generation each): there is no fixed number of
  revocable regions, so the number of processes is limited by memory.

- **The overlay map's size, and aligned units.** Each core's overlay map
  has NXMAP entries, a platform parameter in the platform table's header
  (u16 at offset 22; 16 by default, 4..16; `strata-emu -X N`, the RTL's
  NXMAP parameter). An xmap / xunmap index >= NXMAP is an illegal
  instruction. With xslot = n != 0, xmap needs a far address that is a
  multiple of 2^n (xalign, tval = the offset, after the bounds check); a
  lookup matches far >> n, so a unit's address must be aligned: the kernel's
  units are 2 KiB-aligned in c12, and page_in refuses a program whose c0
  base is not slot-aligned. The kernel publishes NXMAP in the KST
  (G_NXMAP) for the workers' page_in.

- **The Local Stores' sizes.** Each core's D-LS and I-LS are powers of
  two from 4 to 64 KiB (64 by default, chosen independently), a platform
  parameter in the platform table's header (u16 KiB at offsets 24 and 26;
  0 in an older table means 64; `strata-emu -L D[,I]`, the RTL's DLS_KIB /
  ILS_KIB). Every Local Store check uses them (the same lsfault / ifault as
  past 64 KiB), and reset puts the D-LS size in sp. StrataOS 0.1's layout
  (below) needs 64 KiB of each: the boot ROM refuses an OS image that does
  not fit, and every core checks the table at kernel entry; on a smaller
  machine core 0 says so and every core halts. The kernel starts every
  thread with sp = 0x10000, so programs do not set it.

- **A bigger save table.** Each core's capability save table has CTAB
  slots, a platform parameter in the platform table's header (u16 at offset
  20; 256 by default, at least 64; `strata-emu -S N`). `csavex cs, rx` and
  `crestorex cd, rx` (CAP2 functions 6 and 7) take the slot from a register
  and reach all of them; `csave` / `crestore` keep their 6-bit immediate
  (slots 0..63). A slot >= CTAB traps capop with tval = x[rx], before any
  other check but privilege. Supervisor only, like the immediate forms.

### 2.1 Shape

- **Kernel = the system core (core 0) + a dispatcher on every worker core.**
  - The **system core** does only what nothing else can: it creates and
    destroys processes (placing them on cores), hands out memory (arenas,
    1 MiB by default, revoked by address when a process ends), owns the timer (the only
    DEADLINE register) and drives preemption: every **time slice (default
    2 ms, configurable from 100 µs to 100 ms with TUNE)** it stops, through
    core control, each worker that has more than one runnable thread; a
    core running a single thread is never interrupted. It also runs the
    timeouts of timed waits. Its message interface is the ten operations
    of 2.4. Policy lives in servers. Core 0 runs no programs.
  - Each worker's **dispatcher** (supervisor code on that core) runs that
    core's threads: a run queue, context switches, receiving every
    capability that arrives in the core's inbox and handing it to the right
    process, and the core's demand paging of code units.
- **The kernel pages its own code.** Resident: I-LS 0x4000..0x7FFF on every
  core (core 0's own resident code, the event loop and the paging trap,
  sits at 0x7700 and up; workers never run that part). Everything else
  (start-up, the operations of 2.4, exits, ticks) is **kernel code units**
  of 2 KiB in the kernel image's `.far` section (`os/kunits/*.s`), called
  with `xcall` through c12 and paged by the system core's own supervisor
  trap handler into a kernel code cache of NXMAP slots (one per overlay map
  entry: 16 by default, read from the platform table's header at boot) from
  I-LS 0x8000 of the system core, with the same `xslot`/`xmiss`/`xret`
  mechanism programs use. The kernel counts the unit loads (INFO, `uptime`).
  Once start-up is over the units (88 KiB) are copied into T2 after the
  KST and the console rings (2.3), bounced through core 0's D-LS (there is no far-to-far transfer),
  and c12 becomes a read+execute share of the copy (`u_fart2`, called from
  resident code so that no far link into the old image remains): a unit
  then starts arriving after T2's 4 bus cycles instead of T3's 20. Only if
  it fits beside them, decided from the platform table's T2 size: on
  the 64 KiB T2 of the FPGA builds it does not, and c12 stays in T3.
- **Shared state.** The system core and the dispatchers share one 32 KiB
  table at the bottom of the cluster store, T2 (the KST; in T3 if a
  platform's T2 is smaller), accessed only with far atomics (an atomic
  takes about 7 bus cycles in T2, 23 in T3): per-core counters, the published state of each core's thread
  slots, exit events, job records for threads being created, deadlines of
  timed waits. Commands from the system core to a worker (a job record, a
  notification, a kill, a freed zombie, a guest job, halt) are the command's
  words, then the worker's pending word (G_PEND) set, then a doorbell; a
  dispatcher swaps its pending word to 0 on every pass and reads its
  commands only when it was set, so a pass with nothing posted costs one
  atomic. What a dispatcher publishes (slot states, the running pid, the
  runnable count, free pool slots) it writes only when it differs from what
  it wrote last (a copy in its D-LS); the switch and trap timing counters
  only when the core goes idle. In `os/demo.txt` (12 cores) this took the
  KST's atomics from 612,000 to 126,000 and the session's far-bus cycles
  down by 20%.
- **Servers are processes** (user mode, scheduled like any other, each a
  server of one core; up to four servers per core, below):
  - `proc` (pid 1) — the process server: spawning (loading images through
    `fs`, then asking the kernel to create the process), the process tree,
    exit statuses and WAIT, KILL, signals, `ps`, scheduling figures, and
    the **name registry** (the one endpoint every process is born with).
    It is the only holder of the kernel's endpoint apart from `dev`.
  - `dev` — the device manager: holds the device root capability,
    describes the platform, hands out device capabilities (the console's
    ports to `tty`, the disk's ports and node to `blk`, the framebuffer and
    its controller to `ws`), halts the machine.
  - `fs` — the file server. Files, names, tags, the index, program
    images; a client of `db`.
  - `db` — the store (pid 5): the page cache, the trees, commits,
    snapshots, the boot manifest, the store for programs. Reaches the
    disk through `blk` only. The second server of `pipe`'s core: a program
    holds endpoints for four cores only (c1..c4: `proc`'s, `fs`'s, `tty`'s,
    `pipe`'s); `proc` and `tty` must be alone, and on `fs`'s core `db` would
    be switched with `fs` at every call (from 8 cores `fs` is alone, so
    that `db` can trust what comes from there). So `pipe`'s core is where
    programs reach `db` (DBGET, DBSCAN) with no new capability; pipelines
    and the store share it.
  - `blk` — the block device (pid 4): runs of blocks into and out of a
    lent buffer, no cache. The second server of `dev`'s core: `dev` runs
    least, and `blk` is kept off `db`'s core, since `db` calls it at every
    page it reads or writes.
    (`doc/fs-split.md`: the interfaces, and what the split costs.)
  - `tty` — the console server. Owns the console device (output, input,
    break). Line discipline (cooked/raw), the foreground process, Ctrl-C.
    Because it keeps device reads in flight, it is alone on its core.
  - `pipe` — pipes.
  - `ws` — the window server (2.8), started on demand from a shell. Owns
    the framebuffer and, while it runs, the keyboard.
  - `net` — the network server (2.10), started on demand (`net ADDRESS`,
    or by the first program that uses the network). Owns the network
    interface; alone on its core, like `tty`.
  - `swarm` — messages between machines (2.14), started on demand
    (`swarm &`, the LAN disks' rc): relays requests to the servers of the
    other machines of a LAN, and makes theirs to its own servers as its
    `/etc/exports` allows.
  - and any program whose image says it is a server (2.14: the word
    `"SERV"` after `"SYS2"`, as `swarm` and `greetd`), or that the shell
    starts with `-s`: the server of an empty core of its own, which may
    REGISTER names.
- **Boot order.** The kernel itself loads `dev`, `blk`, `db`, `fs` and
  `proc` from the disk (with the firmware's block routines: `fs`, and the
  store under it, must exist before anything can be loaded through it) and
  creates them: `proc` on core 1, `dev` and `blk` on core 2, `fs` alone
  on core 3 (from 8 cores on; a busy server on fewer), `db` on core 5
  (`blk` and `db` as their core's second server, index 1). One that sends to another before that one runs asks again until it
  does (a request to a server that is not there yet comes back -1).
  `proc` then starts `tty` and `pipe` as servers on the next cores without
  a server (4 and 5), then `sh -l` (restarted, with the console back in
  cooked mode, whenever it exits). So the system needs **at least 6
  cores**: the system core and five server cores; the shell and other
  programs share server cores when there are no others. `make boot` uses
  12.
- **Several servers on a core.** A core keeps up to four servers, by
  index (CREATE's flags, bits 12..13). A request names its server in
  header word 48: `0x53 << 56 | index` (byte 7 is 'S'; anything else means
  index 0, the server the core is known by, so a client of one server per
  core never sets it). Each server has its own count of queued requests
  and its own request held in c6 (PARK), and only its own queued and parked
  requests go back with -1 when it ends. A server of index 1..3 does not
  keep a server of index 0 away from its core, nor count as a process when
  a program is placed (servers mostly wait). A busy server (CREATE flag
  bit 14: db, and `ws`, whose `term`s would otherwise be switched with it
  at every frame) does count, heavily: a program goes to its core only when
  no other core has room. From 8 cores on, `fs` is alone on its core (no
  program is ever placed there), which is what lets `db` trust a request
  coming from it; on fewer it is a busy server and shares its core.
- **Forwarding.** A server may pass a request it holds on to another
  server instead of answering it: REPLY with the other server's core as
  the token gives the buffer there, where it is a request like any other
  (its sender stamped from the buffer: the program, not the server that
  forwarded it; header word 48 names the server). The forwarding server
  does not wait. Who answers, and to which core, is the two servers'
  agreement: `fs` forwards a program's DBGET, DBSCAN and DBBATCH to `db`
  with the program's core in header word 56, and `db` takes that word
  only from a request that comes from `fs`'s core (where nothing else
  runs) and is not `fs`'s own, then answers the program itself: three
  messages and no copy where a relay is four and two copies. On fewer than
  8 cores `fs` shares its core and relays them instead. A forwarded
  request that finds the other server's queue full comes back to the
  forwarding core and is sent on again until there is room.
- **Every process time-shares worker cores**, preemptively; there are no
  exclusive cores. A StrataOS program (second code word `"SYS2"`) is one
  thread with no core window. A **multi-threaded process** (`-n N`, and
  the bare-metal examples run as programs) has N threads (at most 6) on N
  distinct, contiguous worker cores that host no server, addressed through
  the `corebase`/`corecount` window as on the bare machine; each thread is
  scheduled on its core like any process (no gang scheduling). Threads
  `cgive` to each other directly; the receiving core's dispatcher queues
  the capability for the owning process and emulates the thread's
  `ctake`/`cpoll`/`tany` (blocking the thread and running something else
  while it waits; the instruction is retried on wake).
- **Placement.** A server goes on the lowest core that has none. A
  one-thread process goes on the least loaded worker core, preferring cores
  that host a server (so server-free cores stay available for threads); N
  threads go on the run of N contiguous server-free cores whose busiest
  core is least loaded. SPAWN can pin a process to a core (the shell's
  `-c N`).
- **Sixteen threads per worker core.** A switched-out thread's capabilities
  must stay on its core (capabilities never live in memory), in the core's
  capability save table: 256 slots on the default platform (its size is in
  the platform table's header; `csavex` / `crestorex` reach every slot,
  `csave` / `crestore` with an immediate slots 0..63). Seven slots, 57..63,
  are the dispatcher's own; the other 249 are a **pool** shared by the
  threads and the queues (the server's queued and parked requests, the
  attachments and gifts waiting for their messages). A thread takes slots
  only for what cannot be rebuilt: memory capabilities (its memory c0, its
  message buffer c5, one capability for its image and save area, which are
  adjacent, or two for a thread of a multi-threaded process, and whatever
  memory it holds in c1..c7). Endpoints (a node and permissions) are minted
  again on switch-in and device capabilities (the clock in c7, a console
  port) are cut again from the device root, so a typical thread holds 3
  slots, a loaded one 1. Every thread record has **10 slots reserved**, all
  a thread can ever need (save area, image share, c0..c7): 16 × 10 = 160,
  and the 89 others, the **general part**, hold the queue entries (48 at
  most). Nothing runs out, so placing a thread on a core with a free record
  is placing it where its slots are. Core 0 places a thread only on a core
  with a free record and a free job record; CREATE fails with -5
  otherwise. `cores` shows each core's free slots.
  The kernel sizes the pool from the platform table at boot. With a 64-slot
  table (`strata-emu -S 64`) a core takes 11 threads with 4 slots reserved
  each (the server 5) and 12 general slots: a thread's extra slots (at most
  8, so the queues keep 4) and the queue entries share them, and a full
  general part refuses a request (back with -1, as a full queue does), a
  PARK (-1), drops an attachment, and keeps a thread whose extra capability
  finds no slot loaded until one frees up.
  Other limits: 64 processes and 64 arenas (the kernel's, `proc`'s, `fs`'s
  and `ws`'s tables), memory (a 46 MiB arena pool), 8 handles per process.
  With 15 cores memory binds first (`tools/test-procs.sh` runs 35 processes
  at once); with 6, the fewest StrataOS needs, the three cores that take
  programs (proc and tty are alone on theirs) hold 16 threads each, 50
  processes, so memory binds there too (the test runs 43 at once; 35 with
  a 64-slot table). With the fixed split of old (24 slots for c0..c7 of
  three threads, 16 for requests, 11 for attachments) a core held three
  threads, and 6 cores 11 processes.

### 2.2 Context switches: the cost is explicit

A thread's state is its registers, its capability registers, its CSRs,
and **the parts of its Local Stores it uses**. On a switch the dispatcher:
1. drains the thread's transfers (every tag but the dispatcher's own);
2. saves x1..x31 and the thread's CSRs into its record (on every trap);
3. saves the thread's capabilities. A thread owns **c0..c7** across
   switches; each one is either described (an endpoint: node and
   permissions; a device capability: base, length and permissions, cut
   from the device root again on switch-in, indistinguishable from the
   original) or put into a slot of the core's save-table pool (2.1).
   Each comes back as it was at switch-out, and only that: c7 holds the
   clock only while the program leaves it there. A c7 that was lent or
   overwritten comes back as it was left (empty, or the other
   capability); the kernel puts the clock back only on CLOCK;
   **c8..c15 are a thread's own only while it is not
   switched out** (the dispatcher borrows c8 and c9 during a trap and
   gives them back); they do not survive a switch, except c15 of a program
   whose image has code units (F_UNITS, below): the switch-in puts its
   image there, a read and execute share;
4. leaves the thread's D-LS where it is: a thread **stays resident**
   (below) while it is switched out, and its D-LS is copied out to its
   **save area** in its arena only when it is evicted: the data extent
   (a StrataOS program's data section; for a bare-metal program, which
   may use any address, all of 0..0x9FFF) without a scratch range, and
   the live stack (sp..0x10000);
5. loads the next thread: its D-LS back in only if it was not resident,
   **code reloaded from the process's image** in its arena (code is never
   saved: it is read-only), the code units its cache held put back into
   their slots and mapped again, its Local Store windows, capabilities,
   registers, `eret`.

**Resident threads.** The program part of a worker's D-LS (1 KiB units
0..39 and 56..63, 48 KiB) is shared out in slices: a thread gets a data
slice as large as its data extent (whole KiB; all 40 for a bare-metal
program) and an 8 KiB stack slice, anywhere in that part, and keeps them
while it is switched out. The Local Store windows map its addresses onto
them: `wdata` takes [0, extent) to its data slice and `wstack`
[0xE000, 0x10000) to its stack slice, so the program sees the same
addresses as ever, and cannot reach another thread's slices or the
kernel's part. A switch to a resident thread moves no D-LS byte. A thread
that has no slices gets free units; when there are not enough, the
threads that ran least recently on the core are **evicted** (saved, as
step 4 says; a dead thread's units are just taken back) until there are.
Two small programs (`cat` and `wc`, two `spin`s) fit side by side and
switch for nothing but their code; two that do not (`pipe` and `db`,
whose extents are 35 and 40 KiB) evict each other on every switch. The
bookkeeping is the worker extension (`os/kunits/wext.s`): code in the
kernel's far image that `wboot` copies to I-LS 0x7700 (core 0's own code
there is never run on a worker; the worker's resident part has no room
left), through a share of the far image core 0 gives each worker. The
code is not relocated: `wcode` stays I-LS [0x8000, 0x10000), and every
switch reloads the incoming thread's code, as before.

Nothing waits for the transfers of steps 4 and 5. A far atomic, `cgive`
and `csend` wait until none of the core's memory transfers is in flight
(the publication rule), so the dispatcher makes every atomic of a switch
(the switch and byte counters, the published slot states and runnable
count, the running pid) before its first transfer; the sizes are known by
then. The save is not waited for either: one core's transfers take
effect, on the Local Store side as well as the far side, in issue order
(invariant I2 of the manual's execution model), so the restore that
follows cannot overtake it, and a store that would overwrite bytes the
save still reads waits (I1). The next thread's code goes first (it is
the I-LS, which no save reads), then the evicted threads' saves (tg14
data, tg15 stack), then, for a thread that was not resident, the restore
(tg12 data, tg13 stack; a first load's data and a code mirror on tg14);
with tags of their own no issue waits for a busy tag, only, past the
fourth, for room in the Transfer Unit's four-entry queue, i.e. for the
code and then the saves to have moved.
The thread then runs while its
D-LS and code stream in: by the as-if-synchronous rule it cannot tell,
since a load, store or fetch that touches bytes still arriving waits for
them. (A program that issues a transfer on one of those tags right after
a switch merely waits for the dispatcher's; `tpoll` may show it busy.)

Two calls let a program reduce or correct what a switch does:

- **Scratch ranges.** `svc` 11 SET_SCRATCH (a1 = D-LS start, a2 = length;
  0 clears it) declares one range per thread, rounded inward to whole
  words, that is left out of the saved and restored data extent. Its
  contents are undefined after the thread has been switched out. The window
  server's strip buffers and display list are scratch.
- **Code mirrors.** Programs that generate code (JITs, e.g. Strata Forth)
  install code into their I-LS at run time with `tgetx` from their own
  arena. The I-LS cannot be read back, so the dispatcher cannot save it:
  such a program declares a **code mirror** with `svc` 7 SET_MIRROR (a1 =
  arena offset of a far copy of its I-LS program range [0x8000, 0x10000),
  a2 = length); from then on the dispatcher reloads the I-LS from the
  mirror instead of from the image on every switch-in. Keeping the mirror
  up to date is the program's job (it writes code there before installing
  it anyway). A program whose generated code is paged (code units: Strata
  Forth) declares only its resident part: the code cache starts after the
  mirror.
- **Code units.** A program's code cache (the I-LS after its resident code
  or code mirror, slots of 2^xslot bytes into which the dispatcher pages
  code units on an `xmiss`) is part of its state like its D-LS. The record
  keeps the unit of every slot (PR_UNITS, written by `page_in`), and a
  switch-in clears the previous process's map, copies each recorded unit
  back into its slot and maps it again. Code in a unit calls resident code
  with a plain link (`jalr`) and is interrupted with its pc in a slot: both
  lead back into the slot, which must hold the same code then (before this,
  a unit interrupted while another program ran on its core resumed in that
  program's code). It costs the cache's bytes per switch-in, which the
  switch counts in its KiB moved; `units` and `forth units.fs` show it.
- **Code units in the image.** An image may carry its code units in a
  section of their own (kind 5, `sasm`'s paged code: its offsets are the
  image file's, units aligned to their size). CREATE marks such a process
  F_UNITS and gives it its image as a capability of its own, a copyable
  read and execute share, even with one thread (otherwise image and save
  area are one capability); `w_incode` copies it into the program's c15 at
  every switch-in, and the program calls its units through c15. `page_in`
  serves a miss outside c0 from c15 (bit 15 of the slot's PR_UNITS entry
  says so, and the switch-in reloads it from there with the xmap table for
  c15 in the worker extension, XE_XMAP15). The units are not in the
  program's memory, and the program cannot write them.
- **Far data.** A program that sets tgeom bit 16 (FA) has its loads and
  stores past the D-LS go through its tag table (manual, "Far loads and
  stores"); a miss (cause 15, dmiss) traps to the dispatcher, whose
  `xdmiss` writes the victim line back to c0 if its way is dirty, brings
  the line in from c0 at the same offset, records it and retries. It
  checks first that the table and both lines lie in the data window and
  inside c0, that c0 may be read and written, and the geometry (lines of 8
  bytes to 4 KiB, at most 4096 sets); a miss it cannot serve ends the
  program with fault 15. `tools/test-far.sh` tests it.

**What the next process may see.** Only its own slices: the windows keep
every other unit out of its reach. Units it is given anew may hold an
evicted or dead thread's bytes, so a thread that was not resident gets
both slices filled whole from its save area (its data window and 8 KiB
of stack, two `tget`s), not just the extent and the live stack. Outside
those, the save area holds zeros (MEMORY scrubs the save areas of every
arena it hands out, CREATE takes only such arenas, the program cannot reach its save
area, and an eviction writes there only the extent and the live stack)
or older bytes of the same thread: never another process's. A first load
takes the zeros and then the image's data section on top (transfers act
in issue order). `tools/test-isolate.sh` checks it: two copies of
`tools/dlsgap.s` pinned to one core, one filling what a switch does not
keep (its data window above the extent, its stack below sp, its scratch
range) with a pattern, the other looking for it in its own at its first
load and after each of 8 switches back. It checks the arenas too (below):
one copy fills all its far memory with the pattern and exits, the next, on
the same granules, must find none of it, and a copy of `dlsgap` cut short
is refused.

Not covered, and why:
- **The I-LS** above a program's resident code and its code units still
  holds the previous program's code and code-cache units. Nothing can read it: loads and
  `tget` use the D-LS, `tgetx` only writes the I-LS, `ltag`/`linst` work
  on the D-LS tag table, and `xcall`/`xret` reach code only through the
  overlay map, which every switch-in clears. A program could only jump
  into it and execute it; overwriting it would cost up to 32 KiB of
  far-bus traffic per switch.

**The kernel's part of the Local Stores is out of reach.** The Local
Store windows (the CSRs `wdata`, `wstack`, `wcode`; the manual's "Local
Store windows") give a thread its own slices and its code, I-LS
0x8000..0xFFFF, and nothing else. A user-mode load, store, transfer,
`ltag`/`linst`, `xmap` or fetch outside them traps (`lsfault`, `ifault`),
so a program can neither read nor write the dispatcher's data at
0xA000..0xDFFF (the records, and so the saved registers, of the other
threads on the core) or another thread's slices, nor copy code over the
kernel's or jump into it; the fault ends it like any other.
`tools/test-isolate.sh` checks it with `tools/lsprot.s`, which tries each
way in, and one more: past its own data window. Far memory is protected
by capabilities either way. A program that reaches past its data extent
or below 0xE000 with its stack now faults instead of writing over
whatever was there.

**What a switch moves.** Measured between two `uptime`s, 8 cores,
`-T virtual` (`doc/ls-windows.md` has the sessions), KiB per switch:

| Workload | Copying every switch | Resident threads |
|---|---:|---:|
| two `spin`s pinned to one core | 69.8 | 13.6 |
| `cat /src/cc.c` | 66.5 | 14.6 |
| `cp /src/cc.c /x` | 69.9 | 14.3 |
| `cat \| wc`, both on one core | 80.7 | 40.4 |
| `cat \| upper \| wc`, all on one core | 75.9 | 39.2 |
| `cc -o hi /src/hi.c` | 78.2 | 61.9 |

What is left is the code, reloaded on every switch, and the evictions
where two threads do not fit side by side (`pipe` and `db` on one core,
`cc`). `doc/ls-switch.md` has the analysis that led here.

**The arena** (1 MiB unless the spawner asked for more, whole 256 KiB
granules, scrubbed when handed out except where nothing reads, see
below), for a process with N threads, with
P = 0xD0000 − (N−1) × 48 KiB. The offsets are from the arena's **layout
base**, E bytes above its start for an arena of 1 MiB + E (a 1 MiB arena:
its start): the parts below sit at the arena's top, and the program's
memory is E bytes larger, [−E, P). The start-up block stays at offset
0x7F000 of c0.

| Arena offsets | Contents |
|---|---|
| [−E, P) | the program's memory (thread 0's c0): 832 KiB with one thread. 0x7F000: the start-up block `proc` writes (pid, parent, handles, command line), read once by `sys_init`. The image's **`.far` section is loaded here at its own offsets** (`.far` labels are arena offsets) |
| [P, 0xD0000) | the save areas of threads N−1 .. 1 (48 KiB each) |
| [0xD0000, 0xF0000) | the program image as `fs` loaded it (128 KiB at most); each thread's dispatcher keeps a read-only share and reloads code from it |
| [0xF0000, 0xFC000) | thread 0's save area (with one thread, the image and the save area are one capability, kept in one save-table slot) |
| [0xFF000, 0x100000) | the message buffer (c5) |

A save area holds the data extent at 0.. (40 KiB at most) and the live
stack at 0xA000.. (8 KiB at most).

**Scrubbing.** An arena's granules may have belonged to another process
before, and nothing of it may reach the new one. MEMORY therefore zeroes
an arena before it hands it out (core 0, 4 KiB `tput`s of a zeroed buffer),
everything the new process can read before it writes it: its program
memory (c0), the save areas (a first load restores the whole D-LS from
them), the message buffer. For an image (MEMORY mode 2, which is how
`proc` asks for the arena of a program it spawns, and how the kernel
loads the boot servers) it leaves two parts as they are: the gap
[0xFC000, 0xFF000), which no capability reaches, and the image area
[0xD0000, 0xF0000). The image area is written by `fs` (or the disk)
only as far as the image goes, and the rest may hold an earlier owner's
bytes; but only the kernel reads that area (the image's headers, and
code, data and the `.far` section where they say), and CREATE gets the
image's length from `proc` and refuses an image whose sections, headers
included, end beyond it. The code goes only into the I-LS, which nothing
reads; the data and the `.far` section become readable, so they must
come from bytes `fs` wrote. An arena of state 6 (issued for an image) is
taken only by CREATE and FREE, never by GSTART, and MEMORY mode 1 (an
extra arena, MORE) is always scrubbed whole.

What the scrubbing costs: 532 bus cycles per 4 KiB (20 to start, a cycle
per 8 bytes), about 117,600 for the 884 KiB of a 1 MiB arena for an image
(136,200 for all of it). Measured with `strata-emu --bus-stats` on the
demo session (`os/demo.txt`, 12 cores, `-T virtual`), the scrubbing was
10,765 transfers, 5.73 M of the session's 17.04 M far-bus cycles (34%);
leaving the image area and the gap alone takes it to 9,295 transfers and
4.94 M of 16.29 M (30%). Software cannot do better: a program reaches all
of its program memory through c0 at offsets of its own choosing (the
start-up block at 0x7F000, `vi`'s register at 0xB8000, `cc`'s and `as`'s
output at 0xC0000), and the kernel cannot see which of it the earlier
owner wrote.

With the **written-page map** (1.2) it can: the kernel
finds the map at boot (K0_PMAP), and MEMORY reads the map's word for each
granule of the arena, zeroes only the pages whose bit is set, waits for
those writes (which set the bits again) and then clears the bits of the
pages it zeroed. Pages it leaves for an image keep their bits. A page
nobody wrote since its last zeroing is not written at all; a page used
for the first time since power-on is (every bit starts set). Without the
map (an older platform, `strata-emu --no-pmap`) it zeroes as above. With
it the same session's scrubbing was 2,188 transfers, 1.16 M of 12.45 M bus
cycles (9%), most of them the first use of each page; reading and
clearing the words adds a few hundred device transfers of 8 bytes. On the
RTL (8 cores, `strata-rtl -T virtual -g none`) the session took
157,503,927 cycles with the map against 160,841,887 without it, 2% less:
most of the session is fixed waits. Measured again on the main of
2026-11-16 (the T2 dispatcher, Local Store windows, the file server
split): without the map 9,738 transfers, 5.18 M of 12.74 M bus cycles
(41%); with it 2,665, 1.42 M of 9.02 M (16%).

The kernel counts switches and bytes moved per process and per core
(shown by `ps`, `cores`, `uptime`, `sched`, and drawn by the window
server). Each worker's dispatcher also times itself with the `cycle`
CSR, and `cores` shows the averages: **cycles per switch**, from deciding
to switch to having issued the next thread's restore (`w_out` + `w_in`),
and **cycles per trap**, from a trap's entry to the `eret` that resumes a
thread, its idle time not counted (on the emulator `cycle` counts
instructions). The sums and counts are published in the KST core area
(CA_SWCYC, CA_NSWP, CA_KCYC, CA_NTRAP) with the other per-core words,
each time the core goes idle (a core that never goes idle shows the
figures of the last time it did).

Measured on the RTL (8 cores, `os/demo.txt`, `strata-rtl -T virtual -g
none`), one row per step of the 2026-11 switch work: the counters alone,
then the isolation fix (whole D-LS from the save area when another
process ran), the KST in T2, a switch that waits for none of its
transfers, and the kernel's code units in T2. Cores 3, 5 and 6 are the
ones that switch (fs and `sh`, pipe and the programs, the two `spin`s
pinned to core 6); per-core cycle and stall totals are dominated by idle
time and the session's fixed waits, so the session total moves little.

| Step | Total cycles | Switches | KiB moved | Cycles/switch (cores 3/5/6) | Cycles/trap (3/5/6) | First load (core 1) |
|---|---|---|---|---|---|---|
| counters only | 151,962,794 | 726 | 33,638 | 17,007 / 11,920 / 8,985 | 18,446 / 16,516 / 19,307 | 52,108 |
| + isolation | 154,186,031 | 738 | 55,116 | 14,403 / 14,294 / 12,654 | 18,226 / 16,942 / 22,751 | 12,860 |
| + KST in T2 | 148,860,825 | 738 | 55,129 | 14,039 / 13,962 / 12,500 | 16,978 / 16,040 / 21,742 | 12,860 |
| + no waiting | 147,362,921 | 728 | 54,699 | 10,674 / 10,355 / 9,589 | 16,449 / 14,670 / 15,379 | 12,201 |
| + units in T2 | 147,662,013 | 730 | 54,856 | 10,667 / 10,478 / 9,588 | 16,452 / 14,787 / 15,375 | 12,201 |

The isolation fix costs bus traffic (+64% KiB moved: 48 KiB in on every
switch between processes, against the extent and stack before) and
about 3,700 cycles per switch on core 6, but makes first loads four
times cheaper (a transfer instead of a 40 KiB store loop). The KST in T2
takes about 1,000 cycles off a trap (some 25 atomics at 7 bus cycles
instead of 23). Not waiting takes a quarter off a switch although the
publishing now counts inside it, and nearly a third off core 6's traps. The
units in T2 save 16 bus cycles per unit paged in (about 550 in the
session): too little to see here. Memory map of a worker core: I-LS 0x0000 boot ROM, 0x4000 kernel,
0x8000.. program code (+ code cache); D-LS 0x0000..0x9FFF program data,
0xA000 kernel data, 0xE000..0xFFFF the program's stack (the kernel uses a
stack of its own in its data).

### 2.3 Messages

A message is a **lent buffer capability**. A program owns a 4 KiB message
buffer (the last 4 KiB of its arena, `c5`): request header 0 op, 8 handle,
16 length, 24 mode, 32 result, **40 the sender's pid** (stamped by the
receiving core's dispatcher, so servers can trust it), 48 which of the core's servers it is for
(2.1: `0x53 << 56 | index`; anything else is the first), 56..63 reserved,
data from 64 (≤ 4032 bytes). A reply is the same buffer coming back with
the result filled in.

- **Sending** is a user instruction: `csend c5, cE` through a send-only
  endpoint capability cE the kernel gave the process. Endpoints name a core;
  the kernel mints them (`cmkep`) for the core where the target server (or
  the system core) runs. The `svc` that follows rings the destination's
  doorbell and waits.
- **Attachments.** A request may carry one capability (an arena lent to
  `fs`, a band of pixels lent to `ws`) and a reply up to two. A request's
  attachment reaches the server in c7; a reply's capabilities arrive in the
  caller's c6 and then c7 (the second one replaces the clock; CLOCK gets it
  back). A client attaches with `svc` SEND, which sends the attachment and
  then the buffer with nothing of that core in between. (Sending the
  attachment with a `csend` of one's own before the message is reliable
  only for a process alone on its core: another process of the same core
  could send in between, and the attachment would ride with its message.)
  A linear capability left in c6 while a call is out makes the reply's
  attachment undeliverable: keep c6 free.
- **c7 is the clock: do not keep or lend other capabilities there.** The
  kernel puts the clock in c7 when a program starts and on CLOCK, never
  by itself afterwards (a switch restores what the register held). Lend
  from another register (c0, or a piece split into c6). A program that
  lends c7 anyway, or receives a reply's second capability there, calls
  CLOCK (`sys_clock`) before it reads the time again: `sys_now` reads
  through c7 and an empty c7 is a `capinv` fault. (Such a program may seem
  to work when it is alone on its core and fault when it shares one: do
  not rely on what c7 holds after a call.)
- **Supervisor calls** (a0 = function; timeouts in ticks, -1 = none;
  result in a0, -2 = interrupted, -8 = timed out):

  | a0 | name | arguments and result |
  |---|---|---|
  | 1 | WAIT_REPLY | a1 = core to ring first (the destination of a message just sent), a2 = timeout, a3 = base of the capability awaited (0 = the own buffer; -1 = nothing: a sleep), a4 = the register it arrives in → 0, -2, -8 |
  | 2 | RECEIVE | servers. a1 = a mask of transfer tags to wait for as well, a2 = timeout → a reply token, the request in c6 and its attachment in c7; or -1 with a1 = the idle tags; or -8 |
  | 3 | REPLY | servers. a1 = token; a2 bit 0: send c7 with the reply, bit 2: send c4 first, bit 1 (`proc` and `dev` only): mint an endpoint for core a3 and send it. Gives the buffer in c6 back to its owner |
  | 4 | YIELD | let the core's other runnable threads run |
  | 5 | EXIT | a1 = exit code (`halt` also exits, with the code in a0) |
  | 6 | NOTIFY_WAIT | a2 = timeout: block until a notification (an interrupt; a child's exit for `proc`) → its bits, or -8 |
  | 7 | SET_MIRROR | a1 = arena offset of the code mirror, a2 = its length (2.2): the code cache starts after it, and is emptied; → 0, a1 = NXMAP (the overlay map's entries) |
  | 8 | PARK | servers. The kernel keeps the request in c6 → its park id |
  | 9 | UNPARK | servers. a1 = park id: the request returns to c6 |
  | 10 | CLOCK | the clock capability is put in c7 again |
  | 11 | SET_SCRATCH | a1 = D-LS start, a2 = length (0: none) (2.2) |
  | 12 | SEND | a1 = endpoint register (1..7), a5 = attachment register (0..7, -1 none), a2..a4 as WAIT_REPLY: the dispatcher sends the attachment and then c5 through the endpoint, rings the doorbell and waits like WAIT_REPLY; -1 (nothing sent) if a register is empty or not a send endpoint |
  | 13 | UNITS | → the code units the dispatcher paged in for this thread, a1 = the slots of its code cache that hold one |
  | 14 | PAGE | a1 = a missed far address (utval of an xmiss), a2 = the pc of the miss (uepc): a program with its own trap handler (which gets its misses) hands one over; the dispatcher pages the unit in as for its own miss and resumes it at once → 0, or 1 if it cannot (2.2) |

  A server that cannot answer a request yet PARKs it and answers after a
  later UNPARK (a reader of an empty pipe, a WAIT for a running child, an
  EVENT with no event).
- **Demultiplexing.** Every capability arriving at a worker's inbox is taken
  by its dispatcher (whenever it runs: on `svc`, on a preemption stop, on a
  doorbell, on an emulated `ctake`, when idle in `tany`). The rules, in
  order:
  1. a piece of the arena of a process being created on this core (its
     base is known from the job record the system core posted): installed
     in the new thread;
  2. a capability whose base is a local process's message buffer: that
     process's reply;
  3. a capability whose base a local process named in WAIT_REPLY (a3): it
     goes to that process;
  4. a capability sent by a core inside the window of a local
     multi-threaded process: a gift between its threads, queued (with its
     sender) for the emulated `ctake`;
  5. a 4 KiB memory capability otherwise: a request for the server of
     the core its header word 48 names (2.1, "Several servers on a core").
     It is queued (16 at most, for all the core's servers) with any
     attachment waiting from the same sender, and the sender's pid is
     stamped into its header. On a core without that server, or with a
     full queue, it is given back at once with result -1;
  6. anything else: an attachment. It travels with the next message from
     the same sending core.

  Who sent a capability and what memory it is decide everything; arena
  containment is not used. A process cannot forge a reply or a request of
  another process, because it does not hold the memory that identifies
  them.
- **When a party dies.** A request whose owner is killed while a server
  works on it dies when the owner's arena is revoked: the server's next
  transfer through it faults, and the server library's guard (`srv_guard`)
  drops the request and returns to the loop. When a *server* ends (the
  window server is started and stopped by the user), the requests still
  queued or parked at it go back to their senders with result -1. (A
  request the server holds in c6 at that moment is not answered: servers
  reply before they exit.)
- **Waking a busy core.** After a send, the sender's dispatcher writes a
  stop request into the destination core's core-control word (dispatchers
  hold a core-control capability), so the destination's dispatcher runs
  within microseconds instead of at the next tick. A core idle in `tany`
  wakes on its inbox anyway.
  The system core rings a worker's doorbell the same way before each
  piece of a new process's arena it gives it: an inbox holds two gifts
  from one sender, and a core that runs one busy thread looks at it only
  when stopped, so the third gift would hold the system core until that
  thread made a call.
- **The system core** has an endpoint too, but ordinary processes never
  get it: only `proc` holds it, and `dev` (to halt the machine and to lend
  the framebuffer).

- **Console rings: output without a message.** Every StrataOS program
  that is not a server starts with a **console ring** in c6: a piece of
  T2 (the cluster store) that it and `tty` reach with far atomics
  (`os/lib/chan.s`: records of a length word and the bytes, published by
  adding to the ring's HEAD). `sys_write` to the console puts each chunk
  into the ring and returns without a message; it falls back to a WRITE
  when the chunk does not fit (the ring is full, or the chunk is longer
  than the ring's data) or when c6 no longer holds the ring: a reply's
  attachment replaced it, or the program used c6 (the ring is copyable,
  so that is not an error; every use checks c6's base, length and
  permissions first, and `sys_msga` drops it from c6 before sending,
  since its callers look at c6 after the reply). Such a WRITE, sent with
  c6 free, has mode bit 1 set, and `tty` answers it with a copy of the
  program's ring. Servers (`sys_server`) and guests use messages.
  - **Where the rings are.** At boot the kernel puts 64 rings after the
    KST, in the KST's atomic segment: a 64-byte header (its first word:
    rings handed out so far), then one ring per arena slot, 1 KiB each
    (on a 64 KiB T2, as on the FPGA builds, 504 bytes), rounded up to
    2 KiB so that the kernel's units copied after them stay aligned. At
    CREATE, core 0 writes the new process's pid into its ring's owner
    word and gives the ring to the core of thread 0 as one more piece of
    the job (F_RING; NEED_R: the only piece in T2, so the dispatcher puts
    it in c6). `tty` gets all of them once at its start: it asks `dev`
    (RINGS), which asks the kernel (RINGS, op 14: `dev` only, once).
  - **Order.** `tty` writes out every ring before it acts on any request,
    so a process's bytes come out before whatever it asks next (a prompt
    before the READ that follows it, earlier output before a WRITE that
    did not fit), and before `proc` learns of its end (CLEANUP). Output of
    different processes is interleaved by ring, not by write.
  - **Reading them.** Ring positions only grow (a ring is never emptied
    when its arena slot passes to another process), so `tty` keeps each
    ring's TAIL itself and reads one word, the HEAD, of each ring handed
    out so far to see whether it holds anything. Between requests it
    looks every `RPOLL` ticks (500 µs), 20 times after the last output it
    found; then it sets the SLEEP word of all 64 rings and waits for
    requests only. A writer that sees SLEEP after publishing sends an
    empty WRITE, which `tty` answers after writing the rings out.
  - **Ownership.** The rings are the kernel's for good (T2 is one
    revocation granule): a process's copy goes when it ends, and the next
    process of that arena slot uses the ring. A copy that a program passed
    on before it ended can only write console output or read what went to
    the console, which any program can do anyway; `tty` checks the lengths
    and positions in a ring and empties a damaged one.
  - **Cost** (RTL, 8 cores, `-T virtual`): a 50-byte write takes 1,995
    cycles of the writer through the ring, 35,353 by message. In the
    shell session (`os/demo.txt`) WRITE messages to `tty` fall from 470
    to 5 (outputs longer than a ring); the 620 requests left are READs
    and process control (CLEANUP, SETFG, CONMODE). The rings' atomics
    (23,800, most of them `tty` looking at HEADs) cost 167,000 bus cycles
    in the session. C programs (`lang/cc/lib/rt.s`) and
    the Forth have their own message code and leave the ring unused.

### 2.4 Services

Common error results: -1 failed / invalid, -2 interrupted, -3 would block,
-4 no such file or program, -5 no free core / not allowed, -6 no memory,
-7 busy, -8 timed out. An operation a server does not know answers -1.

**The kernel (system core)** — ten operation numbers, used by `proc`
(HALT and FBLEND by `dev`):

| op | name | in | out |
|---|---|---|---|
| 1 | CREATE | attachment: an arena from MEMORY already holding the program image at 0xD0000 (as `fs` loaded it) and the start-up block at 0x7F000; mode = the image's length (what `fs` loaded: an image whose sections end beyond it is refused, as the rest of the image area is not scrubbed). Data: u64 pid (`proc` allocates pids), thread count (0 = one time-shared thread), flags (server 2, privileged 8, device capabilities 16, alone on its core 32, give the arena to `proc` at exit 64), a core to pin to or -1, the *core numbers* of the endpoints for c1..c4 (one byte each, 255 = none; the dispatcher mints the endpoints), a0, a1, a2 | 0, data[0] = the first core; the process starts. A server's reply carries a send endpoint to its core. On failure the arena comes back as an attachment |
| 2 | DESTROY | handle = pid | 0: stopped, its arena revoked (every capability it held, derived or lent out dies); `proc` later gets EXITED with the killed bit |
| 3 | MEMORY | length = the size wanted (0: 1 MiB; rounded up to whole 256 KiB granules, at least 1 MiB); mode 1: an extra arena for the process handle = pid (`proc`'s MORE): it is that process's until FREE gives it back, and when the process ends it is revoked and freed with its arena; mode 2 (not with 1): for an image, only CREATE or FREE take it, and its image area and the gap above the save area are not scrubbed (2.2) | 0 and a scrubbed (zeroed) arena with a fresh capability as an attachment, data[0] = its base, data[1] = its size; -6 (no memory, or all 64 arena slots in use) |
| 4 | STATS | | the process count; data: 8 words (cores, free heap, total heap, kernel units loaded, switches, KiB moved, processes, 0), then 32 bytes per core (pid running, runnable, processes, flags; switches; KiB moved), then 32 bytes per process (pid, core, state, flags; threads; switches; bytes moved) |
| 5 | TUNE | length = the time slice in ticks (100..100000) | 0: the preemption time slice from now on; -1 out of range |
| 6 | FREE | attachment: an arena (unused from MEMORY, or returned with EXITED) | 0 |
| 7 | EXITED | sent *by* the kernel to `proc` when a process ends: handle = pid, length = exit status; the arena is attached if CREATE asked for it | |
| 8 | HALT | (`dev`) | stops every core (see "Halting" below) |
| 9 | NOTIFY | handle = pid, length = notification bits | 0: wakes its NOTIFY_WAIT or timed sleep |
| 10 | FBLEND | (`dev` only) handle = pid | 0 and the framebuffer memory as an attachment: every older capability of the framebuffer is revoked and that process is its holder until it ends, when the kernel revokes it again; -7 while a live process holds it; -1 no framebuffer / bad pid |

**`proc` (endpoint c1 of every process: the one it is born with)**

| op | name | in | out |
|---|---|---|---|
| 5 | SPAWN | data: u64 thread count (0 or 1 = one thread, N = N threads on N cores), three handle descriptors (server register << 32 \| server id; the caller's handles that become the child's 0/1/2; -1 none), then "prog args...\0"; length = the text's length; mode bit 0 = no server endpoints (a sandboxed child), bit 1 = pin to core (mode >> 8) & 255, mode >> 16 = the arena's size in MiB (0: 1 MiB; the shell's `-m N`) | pid; -4 no such program, -5 no free core, -6 no memory. A program whose name is exactly `ws` is created as the server of the lowest empty core, a busy one (-5 if there is none) |
| 6 | WAIT | handle = pid (0 = any child), mode bit 0 = do not block | exit status (bits 0..31 code, bit 62 killed, bit 63 faulted with the cause in 0..7), data[0] = pid; -3 still running, -2 interrupted, -1 no child |
| 7 | KILL | handle = pid | 0 |
| 9 | PS | | count; data: 32-byte records u8 pid, state (1 running, 2 ready, 3 blocked, 4 zombie), core, parent, flags (2 = server), threads; 2 reserved; u32 switches, u32 KiB moved by switches; 16 bytes name |
| 16 | INFO | | data: u64 cores, free heap, total memory, processes, kernel units loaded, context switches, KiB moved |
| 17 | SIGNAL | handle = pid | 0 (2.5) |
| 22 | CATCH | handle = 1 / 0 | 0 |
| 25 | LOOKUP | data = a server's name ("fs", "tty", "pipe", "dev", "ws") | 0, and a send-only endpoint to that server arrives with the reply (in c6; `sys_lookup` puts it where the caller asks); -4 none |
| 29 | REGISTER | data = name (1..24 bytes, as for LOOKUP and WHOIS) | 0: the caller is now that server; the entry dies with the process. -5 unless the caller was started as its core's server (the boot servers, `ws` and `net`, a program whose image says it is a server, one started with SPAWN mode bit 2); -6 the registry (16 names) is full; -7 if another live process holds the name |
| 30 | SCHED | handle = 0 read / 1 set (length = slice in ticks, 100..100000) | read: data u64 slice, switches per second (all cores), KiB moved per second, both since the last read; set forwards to the kernel's TUNE: 0 / -1 |
| 31 | CORES | | count; data: 32-byte records u8 core, pid running (0 none), runnable, processes, flags (2 server, 4 alone); 3 reserved; u32 switches, u32 KiB moved |
| 39 | WHOIS | data = name | the pid registered under it (0 for the boot servers); -4 none. `dev` asks it before GRANT_FB |
| 43 | MORE | handle = bytes | 0 and an extra arena of at least that many bytes (whole 256 KiB granules, 1 MiB at least) as an attachment (the caller's c6), data[0] = its size; -6 no memory. Far memory beyond the arena a program is born with, asked for while it runs: the kernel keeps it as the caller's (MEMORY mode 1), so it is revoked and freed when the caller ends even if it was never given back. `sys_more` |
| 44 | LESS | an extra arena as the attachment | 0: it is freed (`sys_less`) |

Three more operations go from `proc` to every server that keeps handles:
36 DUPS (data: owner pid, count, ids: that process now holds these handles
too), 37 CLEANUP (handle = pid: it ended, drop everything it held) and
38 CANCEL (handle = pid: answer the requests held for it with -2).

**Spawning**: MEMORY (an arena) → the start-up block written into it → fs
LOADIMG (the image read straight into the arena) → DUPS at the servers of
the handles passed → CREATE. While it waits for those answers `proc` keeps
the caller's request parked. **Exits**: the dispatcher reports the exit,
the system core revokes the arena and sends EXITED; `proc` sends
CLEANUP to the servers and completes the parent's WAIT.

**`dev`** (via LOOKUP)

| op | name | out |
|---|---|---|
| 23 | DEVS | count; data: the platform table's 32-byte entries |
| 24 | HALT | asks the kernel to stop every core (does not return) |
| 26 | GRANT_FB | 0, the framebuffer memory (the whole 16 MiB window) in the caller's c6 and a device capability for the controller's ports 0x4000..0x400F in c7. -5 unless the caller is the process registered as "ws" (`dev` asks `proc`: WHOIS); -7 while a live process holds it; -1 if the machine has none. There is no operation to give it back: the kernel revokes it when the holder ends, however it ends, and the next `ws` gets a fresh one |
| 30 | GETDISK | (for `blk`) a window on the block device's ports (c6) and a send-only endpoint to the device's node (c7) |
| 31 | GETCON | (for `tty`) a window on the console's ports 0x0000..0x00FF (c6) |
| 21 | GETPTR | (for `tty`) a window on the pointer's ports 0x4100..0x410F (c6); -1 if the machine has none |
| 22 | GETSND | (for any program) a window on the sound device's ports 0x4300..0x4317 (c6); -1 if the machine has none |
| 67 | TIME | 1; data: one 32-byte record, the timer's EPOCH (u64) and ZONE (s64), then 16 bytes of 0. Programs add their clock's NOW (c7, which covers only NOW and FREQ); `sys_time` asks once and caches it |
| 59 | GETNET | (for `net`) a window on the network interface's ports 0x4200..0x421F (c6); -5 unless the caller is the process registered as "net" (WHOIS); -1 if the machine has none |

The framebuffer memory is the kernel's: at boot it makes the window a
revocable region of its own and **lends** it through FBLEND; the
controller's capability is cut by `dev` from the device root.

**Halting** (ISA rule: `halt` drains a core's pending device reads, 1.2).
`dev` HALT → kernel HALT: the system core marks the machine as stopping
and wakes every worker; each dispatcher stops its threads and counts
itself in before its own `halt`; the system core waits (bounded) for all
of them, so that no process can start another read, then writes the
console's release port (completing every break read and a waiting input
read), the pointer's EVENT
port (completing `tty`'s EVENT read), the network interface's CANCEL
(completing `net`'s RX read) and DEADLINE 0 (completing its own
timer WAIT), and halts. `tty` arms its break read
again only after a real Ctrl-C, not after a release; an input read it had
in flight (a reader was waiting for a key) is completed by the same
release, so `halt` typed in a terminal under `ws` stops the machine at
once.

**Time needs no call.** Every process starts with a read-only device
capability to the timer's NOW and FREQ registers (c7): reading the clock is
an 8-byte `tget`. Sleeping is `svc` WAIT_REPLY with a timeout and nothing
awaited (or NOTIFY_WAIT with a timeout).

Every StrataOS program starts with: c0 its arena's program memory, **c1 the
`proc` endpoint**, c5 its message buffer, c7 the clock, and endpoints to
`fs`, `tty` and `pipe` in c2, c3, c4 (absent in a child spawned with SPAWN
mode bit 0); c6 is empty. A bare-metal program run as a process sees
what it would see on the bare machine: its memory in c0 on its core 0 and
the console's output in c2, inside its core window.

**Handles** are per process (8 at most): 0 stdin, 1 stdout, 2 stderr (= the
console by default); each handle names (server, server-side id). The
program library (`os/lib/sys.s`) sends READ/WRITE/CLOSE for a handle to the
server that owns it; SPAWN passes handles to the child (the servers keep
reference counts per process).

**fs (c2)**: 3 OPEN (mode 0 read, 1 write/truncate, 2 append; data = path)
→ id; 1 READ (0 at the end of the file), 2 WRITE, 4 CLOSE (a file opened
for writing gets its new contents when its last reference closes, in one
commit: the disk holds the old contents or the new, never a mixture;
appending extends the contents where they are and commits at the close; a
file has no size limit but the disk's); 11 UNLINK;
12 TAG / 13 UNTAG (data = path, a zero byte, a tag name) → 0, -4, -6 (64
tags in use), -1 (bad tag name); 15 RENAME (data = path, a zero byte, a new path) → 0, -4, -6, -1
(bad new name): the file takes the new path's name and gains its tags
(created if new), keeping its own tags and its contents;
another file of the new name is deleted; 20 CWD (mode 0 get → length, data
= the current tag path, "/" at the root; mode 1 set, data = a path → the new
one as get, -4 no such tag or no file in that view, -1 longer than 120
bytes, -6 table full; mode 2 from `proc` only, data = u64 parent pid, u64
child pid: the child starts in the parent's path); 27 STAT (data = path) → size; 28 LOADIMG (from `proc` when
spawning: data = path, handle = most bytes, mode = arena offset, the arena
as attachment: fs copies the program image into it and the arena goes back
with the reply) → size; 32 STATFS → data: u64 total blocks, used blocks,
files; 33 READBLK (handle = block) → the raw 512-byte block; 34 READALL
(handle = id, mode = arena offset, length = most bytes, the arena as
attachment) → size, the whole file copied in; 35 WRITEALL (handle = id,
mode = arena offset, length, the arena as attachment) → bytes appended to
the file; 36–38 from `proc`; 40 QUERY (a listing: data = a tag
path, none = the current one, handle = a cursor, 0 at first → the count of
files in this part, -4 no such tag; the reply's handle word is the
cursor to ask with again, 0 when that was all, its length word the data's
bytes, its mode word the *facets*: a tag set (bit t = tag id t, ids below
64) of the other tags the files of this part carry; with mode 1 no records
come, the count is of every file and the facets are of them all; data: u64 n and n u32 ids of the path's own tags, then per file {u16
record bytes, u16 name length, u32 tags, u64 size, the name, the file's tag
ids}, each part padded to 8 bytes); 46 FIND (names across the whole file
system: data = a text, handle = a cursor; mode 0: the files whose names
begin with the text, by a seek or two per directory in the names' tree
(a directory's tag ids, a zero word, the name); mode 1: those whose names
hold it, in any case, by reading the records in object order, 384 at most
per part, so that a part may come back empty with a cursor and the asker
can stop between parts; records as QUERY's; `nav`'s search); 41 TAGS2 (data = a path, none = every tag;
handle = a cursor; records {u16 record bytes, u16 name length, u32 id, u64
files carrying it, the name}: every tag, or the tags of that file). The
older DIR (10) and TAGS (14), with names cut to 24 and 16 bytes and 126
records, are gone: no program used them any more. Every call answers -5 when
the disk cannot be read as a store or a page of it fails its checksum.

**The disk is a store.** `fs` keeps nothing on the disk but trees of the
store it is built on, which is another server's, `db` (`os/servers/db.s`,
with `store.s`, `storew.s`, `sblob.s`; `db` reaches the disk through `blk`;
`fs`'s calls of the store are messages to `db`, `os/servers/dbcall.s`, and
`doc/fs-split.md` has the interfaces and what the split costs;
`doc/strata-fs-proposal.md` has the design, `tools/stdb/store.c` and
`fsl.h` the format): ordered key-value B+trees, copy-on-write, in
namespaces. Its own namespace, `fs`, holds the files' records by object
id, their contents (short ones in the tree, longer ones as streams of
extents), the names, an index (attribute, value, object: tags, size, last
change) and a dictionary of tag names. A change is committed by writing
every changed page to free pages, a FLUSH, one meta block and a FLUSH: a
power cut leaves the commit before or the new one, never a mixture, and
nothing is repaired at mount. Every tree page has a checksum. Nothing is
counted in advance: files, tags, names up to 255 bytes and file sizes are
bounded by the disk, and space freed anywhere is reused. UNLINK, TAG,
UNTAG and RENAME are a commit each (the reply means it is on the disk), as
is the close of a written file; a long write commits every MiB. A commit
holds the bytes of one writer at most: when another program writes, or
anything else changes, they are committed first. So when the disk fills
up, the file that did not fit is given up (it stays as it was, its space
comes back when it is closed) and nothing else is lost. A full disk is
never stuck: a change that grows the store stops 128 free pages short,
64 for the allocator's own trees and 64 more that only a change which
frees space may use (UNLINK, a snapshot deleted, a program's batch of
deletes: `fs` marks its calls with header word 48 bit 32), since a delete
copies pages before it frees any. `df` counts those pages as free. The
store's server, `db`, works on trees larger than its Local Stores through a
cache of 124 pages in far memory and three page buffers in its D-LS; `fs`
reads ahead (a walk over a tree is answered from one SCAN of up to 4 KiB of
records), keeps a cache of the small values it has asked db for (its own
writes go through it, so it is never stale; a failed call empties it), and
sends its puts, deletes, writes of at most 512 bytes and renames of a
file's contents with its next call, as items after that call's data
(`os/spec/db.toml`): a file made by `echo > f` costs fs one GET and the
COMMIT. A write that travels this way and fills the disk is reported by
the next call on the file, CLOSE at the latest. A boot object
(`proc`, `dev`, `fs`, `blk`, `db`: what the boot manifest lists) can be written from
inside the OS (`cp new-fs /sys/fs`): at its close its contents are brought
into one run of pages and the manifest is written anew, in the same
commit, so the next boot loads the old server or the new one. It cannot be
renamed or deleted. `fsck` checks the store from inside the OS (every tree page and every
page's use; not the files' records); `build/stdb check IMAGE` checks
a disk from outside, `stdb dump`, `ls` and `get` read one (`stdb snaps`
lists its snapshots, `stdb -s SNAP dump|ls|get` reads it as one has it).
**Snapshots**
(`snap NAME` takes one, `snap` lists them, `snap -d NAME` deletes one,
`snap -r NAME` restores one; fs call 45 SNAP: mode 0 take, 1 delete, 3
restore, data = a name of 1–32 bytes; 2 list → 40-byte records {u64 commit,
name[32]}): a snapshot is the whole disk as of
one commit, under a name. Taking one records that commit's catalog root
and copies nothing; from then on a page born no later than the newest
snapshot is not freed when the live store stops using it but goes on that
snapshot's dead list, and deleting a snapshot frees what was born after the
snapshot before it and passes the rest on to that one. A path whose first
component is `@NAME` is read in the snapshot (`ls /@monday/src`, `cat
/@monday/notes`, `cp /@monday/notes notes` to bring an old version back):
OPEN for reading, DIR, TAGS, STAT, LOADIMG, QUERY and TAGS2 take such
paths; nothing can be written, renamed or deleted there. `df` counts the
pages snapshots keep as used. Restoring makes the file system what the
snapshot shows, in one commit: its trees take the snapshot's roots, the
pages only the state given up used are freed (or kept, where a later
snapshot shows them), and the snapshot's pages that had gone to dead lists
are in use again. The snapshots stay, the restored one too; it is refused
(-1) while a file is open for writing. **Attributes and terms.** A file carries
attributes besides its tags: a name and a value each, a number (given in
digits) or a string of up to 255 bytes (`attr FILE NAME VALUE`, `attr
FILE`, `attr -d FILE NAME`; fs calls 42 SETATTR: data = path, 0, name, 0,
value, an empty value takes the attribute away; 43 GETATTR: data = path →
records {u16 record bytes, u16 name length, u8 type, u8 value length, u16
0, name, value}). They are in the file's record and in the index. A
component of a path that holds `=`, `<` or `>` is a *term*, a condition
instead of a tag: `NAME=VALUE`, `NAME<VALUE`, `NAME>VALUE` over an
attribute, over `size` or over `modified` (the commit that changed the
file last); a value in digits is compared as a number, any other as bytes;
a file without the attribute matches none. In a listing the last component
may be `PREFIX*`. So `ls /src/lang=asm`, `ls '/src/size>100000'` (quoted
for the shell), `ls /bin/ca*`, `cat /t/colour=blue/a2`. A path that
creates cannot hold a term. Terms narrow what the tags give by looking at
each file's record; a path without tags that has a `NAME=VALUE` term is
answered from the index (only the files with that value are read), while
`<`, `>` and `PREFIX*` alone still read every record. **The store for
programs.** A program can keep data of its own in the store, beside the
file system: in a namespace of its own, in named trees of keys and values
(bytes, in key order; a key up to 480 bytes, a value up to about 1,000,
with 4 KiB pages). Three calls of `db` do it, sent to `fs`, which
forwards them to `db` (`db` answers the program), or, for DBGET and
DBSCAN, to `db` itself through the endpoint for `pipe`'s core with header
word 48 = `0x53 << 56 | 1` (DBBATCH only through `fs`: it then falls
between two of `fs`'s requests); each request's data starts with
{u8 namespace name length, u8 tree name length, u16 key length, u32 0} and
the two names: 64 DBGET (then the key) → the value; 65 DBSCAN (then a key;
mode 0 from it on, 1 after it) → as many records {u16 key length, u16
value length, u32 0, key, value} in key order as fit, to be asked for again
after the last key; 66 DBBATCH (handle = items; items {u8 1 put / 2
delete, u8 0, u16 key length, u16 value length, u16 0, key, value} from
the next multiple of 8) → all of them in one commit, or none. A namespace
and a tree are made by the first write. Namespaces made this way are
public (any program names them); `fs` is private and refused. `os/lib/kv.s` wraps them for assembly programs (`kv_open`,
`kv_get`, `kv_put`, `kv_del`, `kv_scan`), `db.fs` for Forth (`kv-open`,
`kv-get` ...; `forth db.fs get NS/TREE KEY`). `db put
NS/TREE KEY VALUE`, `db get NS/TREE KEY` and `db del NS/TREE KEY` use
them from the shell. Inside the OS,
`db` shows the store's trees (`db`: the trees with their roots and heights;
`db fs/name`: a tree's records; `db -p PAGE`: one page's cells, so a tree
can be walked by hand), and `wdb` does the same in a window: it opens on
the same list of trees, Enter opens the tree at hand at its root page and
then a branch's child, Backspace goes back (to the list from a root), j/k
move, t returns to the list. Both read the disk as it was last committed, with READBLK
(`os/lib/stview.s`).

**A directory is a set of tags.** A file has a name and carries any number
of tags (names of 1–255 bytes, no `/`). The set of a file's tags is its
directory: a file tagged `src` and `demo` is in `/src/demo`, which is also
`/demo/src` (the order of a path's tags does not matter), and nowhere
else; a file with no tag is in the root. **A name is unique within a
directory**: `/src/x`, `/src/demo/x` and a root `x` are three files.
Every name `fs` takes is a *path*: components separated by `/` (empty ones
are skipped). The last component is the file's name; the ones before it
are the tags of its directory, all of them. `/doc/motd` opens the motd
whose only tag is `doc`, and `motd` alone means the current directory: at
the root, a file with no tag (-4 if there is none). Opening for writing
(or appending) makes the file in that directory if it is not there,
creating tags that do not exist yet: `echo hi > /notes/todo`; a file
replaced by a write keeps its place. QUERY takes a path and lists the
files of that directory; when its last component is not a tag but names a
file of the directory the others make, it lists that file. UNLINK through
a path deletes the file. TAG and UNTAG move a file: TAG into the directory
of its tags and the ones given, UNTAG into the one without them, all the
tags of a request at once (data: the path, a zero byte, the tags' names
with a zero byte between them; a first name `/` empties the set first,
which is `retag`); refused (-1) when that directory has a file of the
name. RENAME moves a file to the new path's directory under the new
path's name; a new path without any `/` changes only the name. A file
that is there is replaced. A tag that no file carries any more
disappears. A component `-tag` *excludes* in a listing: `ls /src/-demo`
leaves `demo/` out of the subdirectories shown. A path that creates
(opening for writing, RENAME's new path) cannot exclude (-1), and a tag
name cannot start with `-`. A directory can be as deep as a key allows
(the name index's key is the tag ids, four bytes each, and the name, 480
bytes with 4 KiB pages), and a path names at most 16 tags.

**Programs** are files like any other. `proc` passes the pid of the
process that starts a program to `fs` (LOADIMG, in the mode word's upper
half), and `fs` reads the program's path from that process's directory; a
name without `/` that is not there is looked for in `/bin`, then in `/sys`.
So `ls` runs `/bin/ls` from anywhere, a program made in the current
directory runs by its name there, and `/demo/hello` names one exactly. A
process is called by the last component of its path. The Forth system
looks for a file named without a directory (`forth ls.fs`, `include
/sys.fs`) where it is asked first and then in `/forth`.

**The current tag path** is the tag-system analogue of a working
directory. `fs` keeps one per process (a table of 64 entries of at most 120
bytes, one per live process that is not at `/`) and reads every path that
does not start with `/` under it: the requester's path (from the sender pid
the kernel stamps), a `/`, then the path. So in `/src/demo`, `cat hello.s`
opens `/src/demo/hello.s`, `ls` (QUERY with
no path) lists the files of that directory and their facets, `ls x/` narrows to
`/src/demo/x`, and `echo hi > notes` creates notes tagged src and demo.
Every path is then normalized: `.` components go and `..` takes the one
before it away (never above `/`), so `cat ../f` works too. When creating,
exclusions that come from the current path are dropped (in `/notes/-work`,
`echo x > f` gives f the tag notes); one written in the path itself is -1
as before. CWD set takes a path relative to the current one (`..`, `a/b`,
`-x`, or absolute) whose every component is a tag that exists, or `-` and
one; at least one file must match the result, so that `cd` cannot leave a
process in an empty view (-4). If the tags of a current path go away later
(the last file carrying one is deleted), relative names in it answer -4
until the process changes it; `/` always works. **Inheritance**: `proc`
sends CWD mode 2 (parent, child) while it spawns, after LOADIMG and before
CREATE, so a child starts where its parent is before it can send anything;
CLEANUP (the process ended, or CREATE failed) frees the entry.
Every client gets this without doing anything: the programs on the
library, Forth's file words and `include` (its platform layer talks to `fs`
directly), servers such as `httpd`. A name a program got from a listing is
unique in that directory only, so such a program asks with the listing's
path in front of it (the shell's completion of programs: `/bin/NAME`).

**Subdirectories.** QUERY also answers the other tags of the files in deeper
directories: these are the subdirectories. `ls /src` shows the files of
`/src`, then `demo/`; `ls /src/demo` shows the files of that subdirectory,
`cd /src/demo` works there, and a file made there is in it and not in
`/src`. A reply carries the files of deeper directories as records without
a name (bit 31 of the count of tags set): they are not listed, their tags
are the subdirectories (the reply's mode word has them as a tag set too,
for the ids below 64). Since a directory is a set of tags, `/demo` shows
`src/` as `/src` shows `demo/`: both lead to the same place. `ls /` shows
the root's files, then every directory (the tag set has every bit set).
A path naming one file has
no facets. The shell's Tab completes facets in a path like folders (`cat
/sr` Tab gives `/src/`, with no space after it).

**`cc`** (`lang/cc/`, its design in `lang/cc/DESIGN.md`) is a C99 compiler
on the disk: `cc [-o OUT] [-h KIB] FILE.c` reads the file through `fs`,
writes a StrataOS program image (an STX2 file with the `"SYS2"` marker, the
run-time library at the start of both Local Store sections, the heap inside
the data section so that a context switch keeps it) and exits with status 1
after printing `file:line: message` for the first error; `-p` pages the
program's code in 4 KiB units. It needs its own code units, `/bin/cc.u`,
which its start-up code loads into the arena and the dispatcher pages from
there, and `/bin/cc.lib` (the library, its headers, the instruction table
of `asm("...")`). `cc` is `lang/cc/cc.c` compiled by itself. The bootstrap
compiler in assembly, `cc0` (with `/bin/cc0.lib`), and the compiler's
source, `/src/cc.c`, are on the disk too (and `cc0`'s, `cc.s`, the `cc-*.s`
beside it and its runtime, in `/src/cc`), beside the C examples (`hi.c`,
`calc.c`, `asm.c`, `sort.c`, `math.c`, `vla.c`, `cmp.c`): `cc0 -p -h 0 -o cc1 /src/cc.c` compiles the
compiler on the machine.

Utilities: `ls [-t] [PATH]` (files, then facets as `tag/`; `-t` adds each
file's tags; no PATH: the current tag path), `cat`, `cp [-t] SRC DST` (a copy; DST's path says where it is,
`-t` then moves it into the directory of its tags and SRC's; DST must be
another path),
`mv SRC DST` (RENAME, a move: `mv /notes/a /todo/a` or `mv /notes/a /todo/`
takes it from notes to todo, `mv /notes/a b` renames it where it is; a file
that is there is replaced),
`rm FILE...`, `touch FILE...` (creates empty files), `tag FILE
TAG...`, `untag FILE TAG...`, `retag FILE [TAG...]` (each moves the file
once: into the directory with these tags too, without them, of exactly
these),
`tags [FILE...]`, `df`; the shell completes file names and facets behind a
tag path (`cat /doc/mo` Tab).

**Bare-metal programs and redirection.** A program without the marker has
no library, so `prog < in > out` uses 34/35: `proc` has `fs` copy the
input file into the arena at 0x80000 (a0 = its length, a1 = 1; 256 KiB at
most); at exit the arena comes back to `proc` with EXITED, and `proc`
appends arena[0xC0000, + exit code) (64 KiB at most) to the output file;
the status becomes 0. `as < hello.s > hi` works this way.

**tty (c3)**: 1 READ (mode bit 0 = do not block; cooked: echo, Backspace,
returns one line or what was typed before 0x04, 0 = end of input; raw: no
echo, whatever bytes are there, at least one, and a READ that does not block
and finds nothing (-3) has one byte read ahead, so a program that polls sees
the rest of an escape sequence: `vi` telling Esc from an arrow's ESC [ A;
CR → LF in both), 2 WRITE,
4 CLOSE (0), 18 SETFG (handle = pid), 19 CONMODE (0 cooked, 1 raw); 36–38
from `proc`. READ mode bit 1 (raw, for `ws`) asks for the pointer's events
too: the READ is also answered when events wait, the answer's mode field
says how many (up to 8), and they follow the data at offset 32, 8 bytes
each as the device gives them; the result counts key bytes only, so 0 with
events is not the end of input. `tty` owns the pointer because a device
read that waits may only be kept by a process alone on its core (the
dispatcher saves a switched-out program's D-LS, and that save would wait
for the read); it reads the pointer only once a reader has asked for its
events, and drains the device's queue (STATE) when an event arrives. The
tty never blocks on its device: the break read is always
in flight and one byte of console input is read only while a reader waits
(so type-ahead is not echoed early), and its RECEIVE names both tags.
Ctrl-C: "^C" is echoed, a partial line is dropped and `proc` is asked to
SIGNAL the foreground process.

**pipe (c4)**: 8 PIPE → read id | write id << 8; 1 READ (mode bit 0 = do
not block; waits while empty; 0 at the end, when no writer is left),
2 WRITE (returns the bytes taken, at least 1: the library writes the rest;
waits while full; -1 with no reader), 4 CLOSE; 36–38 from `proc`. Up to 8
pipes of 2 KiB; one waiting reader and one waiting writer per pipe (another
gets -7).

**Waiting on several things.** A process blocks in one `svc` at a time.
To wait on several sources, a client sends a request that the server holds
until something arrives (through a second message buffer if needed) and
waits with WAIT_REPLY / NOTIFY_WAIT with a timeout; a server's RECEIVE
takes a timeout and a tag mask. `ws` and `sh` never busy-wait the CPU.
(POLL is not an operation.)

### 2.5 Ctrl-C and interrupts

- The tty server has a foreground process (SETFG; initially pid 1). Ctrl-C
  → the tty server asks `proc` to SIGNAL it. (It does not wait for the
  answer: `proc` may itself be calling the tty.)
- An interrupt to a process that does not catch interrupts kills it
  (DESTROY). To one that catches them (CATCH 1): `proc` answers the WAIT it
  holds for that process with -2, or remembers the interrupt for its next
  WAIT; sends CANCEL to `tty`, `pipe` and `net`, whose held requests
  return -2; and
  sends NOTIFY to the kernel, which wakes a sleep or NOTIFY_WAIT.
- The shell catches interrupts, gives the console to a foreground job with
  SETFG and takes it back after, and SIGNALs the job when interrupted while
  waiting for it. The window server catches interrupts and forwards them
  to the focused window's process. `vi` catches them: Ctrl-C reaches it as
  a read that returns -2, which it takes as the key Ctrl-C (2.12).

### 2.6 Terminal output subset

Programs write plain bytes to stdout. The console passes them to the host
terminal; `term` windows interpret this subset and ignore other
escape sequences: `\n`, `\r`, `\b`, `\t`; ESC [ K; ESC [ n C / D; ESC [ 2 J;
ESC [ H; ESC [ r ; c H; ESC [ ... m with 0, 1, 30–37, 90–97, 40–47, 7
and 27 (reverse video on and off: a cell's foreground, its dim colour, or
white for black and grey, becomes its background and its background,
black if none, its foreground);
ESC [ ? 25 l / h (the cursor off / on while a program draws); ESC [ 6 n
(where is the cursor: `term` answers ESC [ row ; column R on the program's
standard input, as a terminal would type it; `vi` learns the window's size
this way). Other sequences, private ones (ESC [ ? ...) too, are ignored
whole.

### 2.7 The shell (`sh`)

- `sh [-l] [-i] [-c "command"] [FILE]`: `-l` login (runs `rc` first; at the
  end of console input it halts the machine), `-i` interactive even if
  stdin is not the console (`term` uses it), `-c` one command line, FILE a
  script (64 KiB at most; `source` nests three deep). Without any of these
  and with stdin not the console it reads commands without a prompt.
- Line editing: left/right, Home/End, Backspace, Delete, Ctrl-A/E/K/U/W
  (also Ctrl-B/F/P/N), up/down history (32 lines), Tab completion of
  commands (builtins and the programs on the disk) and file names (the
  common prefix; a second Tab lists the candidates; under a current tag
  path its files and facets), Ctrl-L clear, Ctrl-D on
  an empty line exits, Ctrl-C abandons the line. The prompt (`strata$ `)
  shows a non-zero last status and the current tag path. The console is raw only while a line is
  being typed; jobs run with it cooked.
- Syntax: quotes, `\x`, `$?`, `$$`, `$NAME` (`set`/`unset`), `;`, `&&`,
  `||`, pipelines up to 4 stages, `<`, `>`, `>>`, `&` (anywhere in a list),
  `#` comments; `-n N prog` (or `run -n N prog`) runs N threads on N cores;
  `-c N prog` pins the program to core N; `-m N prog` gives it an arena of N MiB.
- Jobs: `jobs`, `fg [%n]`, `wait [%n|pid]`, `kill %n|pid`; a finished
  background job is reported before the next prompt.
- Builtins: help, echo, set, unset, history, jobs, fg, wait, kill, sleep
  (decimal seconds), time, clear, source, exit, halt, run, true, false,
  cd, pwd.
- `cd [PATH]` sets the current tag path (2.4): `cd TAG` appends a tag,
  `cd a/b` both, `cd -x` an exclusion, `cd /x/y` replaces, `cd ..` drops the
  last component, `cd` or `cd /` goes back to every file; a tag no file
  carries (or a view with no file) is refused: `sh: cd: no such tag: PATH`,
  status 1. `pwd` prints it (`/` at the root). Away from the root the
  prompt shows it: `strata:/src/demo$ ` (at the root it stays `strata$ `).
  A `cd` in a pipeline or in the background runs in a child shell and does
  not change the shell's own path.
  A builtin in a pipeline or in the background runs in a child shell.
- Programs on disk: ls, cat, cp, mv, rm, touch, df, tag, untag, retag,
  tags, ps, free, uptime, date (the local date and time: the timer's
  EPOCH and ZONE, through `dev`'s TIME),
  devs, hexdump, cores,
  sched (`sched` shows the slice and switch rates; `sched 500us` / `sched 5ms`
  sets it; `rc` may set it at boot),
  seq, grep, wc, upper, spin, as, units, vi (the editor, 2.12), nav (the
  file navigator, 2.12), and the
  examples (all but `clock` and `gfx`, which need the device root that only
  `dev` holds).
- **In Forth.** Most of these also exist as Strata Forth programs,
  `forth NAME.fs ARGS` (`lang/forth/progs/`, README "The ports of
  os/progs"): seq, cat, upper, wc, grep, hexdump, touch, rm, cp, mv, tag
  (untag, retag), tags, ls, df, free, uptime, devs, cores, ps, sched, spin
  and units, with the same arguments, output, errors and exit codes. They
  share `sys.fs` and are packed into one disk file, `progs.pk` (the
  directory had room for 128 files then), which Forth's `include` looks in for a
  name that is no file. A start costs about 2.5 M instructions more than the
  assembly program; long inputs about 1.1 to 1.8 times its instructions.
- Not there: globbing, `2>`; completion
  assumes an 80-column terminal, and a line longer than the terminal's
  width redraws wrongly.

### 2.8 The window server (`ws`) and its clients

The graphical UI is a **window server** plus **client programs**. The
window server is the only process that touches the framebuffer and the
keyboard; it draws the desktop (tiles, edges, the status strip) and
composites what clients draw. Clients never see the framebuffer.

**`ws`, the window server** (`os/ws/ws.s`; started by running `ws` from a
shell):
- `proc` creates a program named `ws` as the **server of the lowest empty
  core** (-5 "no free core" if every core has a server). It stays an
  ordinary child of the shell (WAIT, `kill` and Ctrl-C work; `ps` shows it
  as a server). Other processes may time-share its core. When it ends,
  the kernel clears the core's server slot and revokes the framebuffer,
  its registry name goes, clients blocked in a call get -1, the console
  returns to the shell, and `ws` can be run again.
- It registers as "ws", takes the framebuffer (GRANT_FB: the memory
  capability and a device capability for the controller's PRESENT/VSYNC
  ports) and the keyboard (it becomes the tty foreground and switches the
  console to raw), and catches interrupts.
- **The keyboard without polling.** `ws` lends a second message buffer to
  `tty` as a READ. The answer is not its own c5, so its core's dispatcher
  queues it as a request for the core's server, which is `ws` itself: a
  key wakes its RECEIVE exactly as a client's request does. The same READ
  brings the pointer's events (mode bit 1, above).
- **The pointer.** `ws` draws a cursor over everything. A press focuses
  the tile under it; in the palette a click on a program runs it, a click
  outside closes it, and the wheel moves the selection. The window under
  the pointer gets events: presses and releases, moves while a button is
  held, the wheel (EVENT kinds 6 pointer and 7 wheel: value = u16 x, u16 y
  in the surface, then the device's bytes 4..7). `term` scrolls back
  through its history with the wheel (three rows a notch; output returns
  it to the bottom).
- **Key help.** When the splash ends a panel lists the key bindings over a
  dimmed desktop; any key (a whole Alt+key or escape sequence) or click
  dismisses it and is not passed on (Alt+Shift+W, the scripts' pause, still
  works). Alt+? shows it again.
- One loop: wait (RECEIVE with a timeout: a request, a key, or the next
  thing due), serve, tick (slides, fades, pulses; every 250 ms the cores,
  processes and slice from `proc`), deliver events to waiting clients
  (parked EVENT requests), draw the damaged rectangles, one PRESENT. It
  never busy-waits. Its strip buffers and scene (24 KiB of D-LS) are a
  scratch range (SET_SCRATCH).
- **Drawing through transfers.** No store can reach the framebuffer. The
  screen is a display list; the renderer (`os/lib/gfx.s`) walks each
  damaged rectangle strip by strip, drawing rows into a D-LS strip buffer
  that leaves with one `tput`; a blit of a window's surface is a `tget` of
  the source row straight into the strip.
- Draws a 28-pixel **status strip** (below) and **tiles** the windows under
  it: 1 window full; 2 side by side; 3 one left, two stacked right; 4 a
  2 × 2 grid (at most 4).
- **A window alone.** Alt+F makes the focused window **full screen**: it
  covers the whole screen, the strip too, and has no frame, so its client
  gets every pixel; a sign in the top right corner (`FULL SCREEN · ALT+F TO
  LEAVE`) says so for a few seconds. Alt+Z makes it a **single tile**: as
  large as if it were the only window, with the strip and its frame, whose
  tag ends `· SINGLE`. In both the client is told its new size as on any
  change of the tiling (a resize event) and draws again; the other windows
  keep running and keep their places in the tiling, but are not drawn and
  get no pointer events (every pointer event is for the window shown). The
  same key again brings the tiling back exactly as it was; the other key
  changes from one mode to the other. Moving the focus (Alt+1..4,
  Alt+arrows) shows the newly focused window alone instead. A new window
  brings the tiling back, and so does the end of the window shown (closed,
  or its process ended); the end of a window that is not shown does not.
  The palette and the key help are drawn over a window alone as over the
  desktop (a program started from the palette is a new window). `term`'s
  grid holds the 50 rows of a 1280 × 800 screen.
- Text drawing uses an original public-domain 8 × 16 cell font (plus a
  5 × 7 small-caps font for labels) and is available to clients (TEXT).
- Keys (Alt+key as the window's keyboard sends it, 1.4: ESC [ 27 ; 3 ;
  code ~, Alt+arrows ESC [ 1 ; 3 X): Alt+Enter starts a new `term` window; Alt+Q
  closes the focused window (its client gets a close event, and is killed
  after 400 ms if it does not go away); Alt+arrows / Alt+1..4 move focus;
  Alt+F makes the focused window full screen and Alt+Z makes it the only
  tile, and the same key again puts it back (below);
  Alt+P or Alt+Space opens the command palette; Alt+Shift+Q quits the window server
  (the console returns to the shell); Alt+Shift+H halts the machine;
  Alt+Shift+W makes the server ignore the keyboard for a second (for
  scripted input in tests and demos); Alt+? shows the key help. Every
  other key is an event for the focused window: Esc followed by a key is
  Esc and then that key, whatever the timing (tty gives raw input in whole
  keys: an ESC [ is never cut between two reads, and an ESC with nothing
  after it for 50 ms goes alone; so an ESC that ends a read is the Esc
  key). A key's bytes reach the window in one event, and the Esc key ends
  its event: a client takes an ESC that ends an event for the Esc key,
  with no timing of its own. An Alt+key the server
  does not bind reaches the window as ESC and the key (as a terminal's
  "meta sends escape"), Alt+Home, End, Delete, Page Up or Down as the key
  alone. Ctrl-C closes the palette, or SIGNALs the focused
  window's process.
- Redraws only damaged areas and writes PRESENT once per batch.
- With no window it opens a `term`. `ws PROGRAM` starts with that program
  in the first window instead (`ws wdoom`); when it ends, a `term` opens
  as usual.

**Look and feel: futuristic, not a desktop clone.** No title bars with
buttons, no overlapping windows, no mouse metaphors. The screen reads as an
instrument panel of the machine itself, and makes the machine's explicitness
visible:
- **Palette**: near-black blue background (#070A12) with a faint 16-pixel
  grid (#0C1320) and small crosses every 64 pixels; edges in deep teal
  (#1F6F8B); accent cyan (#4DE1FF); focus amber (#FFB347); text pale
  blue-white (#CFE8FF); dim text (#5B7088); terminal colours are a matching
  neon set.
- **Tiles float** on the grid with 6-pixel gaps between them. Each has a
  1-pixel luminous edge with a faint inner line and **cut corners** (45°
  chamfers of 6 pixels); the focused tile's edge is amber with a soft outer
  glow. Instead of a title bar, a small **tag** is cut into the top edge:
  `▸ TERM · PID 7 · CORE 3`, in small caps.
- **The core lattice** (the 28-pixel status strip at the top): the STRATA
  wordmark; one cell per core, lit by what it is doing: the colour of the
  process running on it (each process gets a hue), dark when idle, the
  system core marked `K` and server cores with a corner mark; a context
  switch on a core makes its cell **pulse** briefly. Then the window list
  (the focused one in amber), uptime, process count, context switches per
  second and the clock (the local time of day: the timer's EPOCH and ZONE,
  asked of `dev` once at start). It is the machine's heartbeat, the explicit cost of
  multitasking made visible.
- **A switch-cost readout**: a second tag at the right end of each tile's
  top edge (`CTX · 148.2 KIB`): KiB moved by context switches for that
  process, updating live.
- **Command palette**: Alt+P (or Alt+Space, which host systems often
  take) opens a centred input line over a dimmed
  screen (`launch ›`), with completion of program names; Enter starts the
  program in a new tile (`term`, `wmandel` and `wclock` make their own
  window; anything else runs as `term COMMAND`).
- **Motion**: when the layout changes, tiles slide to their new places over
  twelve frames; a new tile fades in. Only damaged areas are redrawn.
- **Boot splash** when `ws` starts: the word STRATA drawn as horizontal
  layered bands (strata) that settle into place, then the first tile opens.

**Surfaces: the server keeps them, clients lend bands.** Memory
capabilities are linear, so a surface cannot be writable by a client and
readable by the server at once; and revocation is the kernel's
alone (2.0), so the server cannot hand a client memory that it could later
take back. The model is therefore the reverse of "the server lends a
surface":
- Each window's surface (tile width × tile height × 4 bytes, XRGB8888)
  lives **in the server**, in the framebuffer window after the screen's
  pixels: 2 MiB per window, or the last 4 MiB for a single full-size tile.
  (So the screen itself may take at most 4 MiB; the default 1280 × 800 fits.) The
  server can redraw any window at any time (slides, the palette's dim)
  without asking its client.
- A client draws into a **band**: memory of its own arena used as a strip
  of the window, full width and as many rows as fit. To show what it drew
  it lends the band to the server as the attachment of a DAMAGE request
  (`svc` SEND); the server copies those rows into the surface (`tget`,
  `tput`), composes the screen, and gives the band back with the reply.
  While the band is lent the client cannot write it, so the server never
  reads a half-drawn row.
- A resize changes only the numbers: the client learns the new width and
  height from the resize event and draws again. Nothing is revoked.

**The protocol** (ops sent to the "ws" endpoint from LOOKUP; client
library `os/lib/wsclient.s`):

| op | name | in | out |
|---|---|---|---|
| 40 | CREATE | mode bit 0 = interrupt me (SIGNAL) when events wait and I am not in EVENT; data: u64 width, u64 height (ignored: the tile decides), title (8 bytes) | window id; data: u64 width, u64 height of the surface. -7 no room (4 windows) |
| 41 | DAMAGE | handle = window; data: u64 x, y, w, h, stride; attachment: the band holding those w × h pixels from its offset 0 (rows `stride` bytes apart; 0 = w × 4). Without a band: just redraw the rectangle | 0; the band comes back with the reply |
| 42 | TEXT | handle = window; data: u64 x, y (pixels), fg, bg (XRGB; -1 = no background), then the string (length = 32 + its bytes) | 0: drawn into the surface by the server, 8 × 16 font |
| 43 | FILL | handle = window; data: u64 x, y, w, h, colour | 0 |
| 44 | EVENT | handle = window; mode bit 0 = do not block; length = timeout in ticks (0 = none) | 0; data: u64 kind (1 key, 2 resize, 3 close, 4 focus in, 5 focus out, 6 pointer, 7 wheel), u64 value (key bytes, first in the low byte; pointer and wheel: u16 x, u16 y in the surface, u8 buttons, s8 wheel y, s8 wheel x, u8 the device's kind), u64 width (for keys: the number of bytes), u64 height. -3 none (mode bit 0), -8 the timeout passed |
| 45 | DESTROY | handle = window | 0 |
| 46 | TITLE | handle = window; data = title (8 bytes) | 0 |

Every operation answers -1 for a window that is not the caller's. A
window whose process ends is removed.

**Clients**
- **`term`**: a terminal emulator client. Creates a window and runs `sh -i`
  with one pipe as its standard input and another as its output
  (`term COMMAND` types COMMAND into that shell first). It interprets the
  terminal subset of 2.6 (`os/ws/term.s` is its grid, parser and renderer),
  writes key events to the shell's input pipe, and turns Ctrl-C into SIGNAL
  to the shell; a cursor position report a program asks for (ESC [ 6 n)
  goes into that pipe too. It blocks in READ on the output pipe and asks the server
  (CREATE mode bit 0) to interrupt it when events wait: the READ returns
  -2 and the events are fetched without blocking. Nothing is polled.
- **`wmandel`**: renders the Mandelbrot set, DAMAGEs rows as they finish,
  re-renders on resize, quits on close or `q` (renderer: `os/ws/wmandel.s`).
- **`wclock`** (small): a clock window showing the local time of day,
  updating every second, to show timers + damage (renderer: `os/ws/wclock.s`).
- **`wdoom`**: a first-person shooter in the manner of Doom (a textured
  grid raycaster: walls, floor and ceiling, doors, three kinds of monster,
  a pistol, pickups, a status bar), with art and sounds from Freedoom in a
  data file, `/ws/wdoom.dat`. It draws the 320 x 200 picture in slabs of
  32 columns (the D-LS has no room for more), scales it by the largest
  whole factor that fits its tile, lends each group of slabs as a DAMAGE
  rectangle narrower than the window (x, w and stride of its own), pauses
  when it loses the focus, and mixes its sounds for the sound device when
  the machine has one. `wdoom demo` plays a recorded run one tic a frame
  and reports the frame rate. `os/progs/wdoom.s`, `os/progs/wdoom/`,
  `os/progs/PLAN-wdoom.md`.
- **`kira`**: Princess Kira, four gentle games for a small child, with no
  enemies, no timer and no way to lose: a menu and its activities, one at
  a time; the pointer and the keyboard both do everything (the arrows
  move a hand that Space presses). In Friends, Kira walks through her
  castle and garden a cell at a time (an arrow key is a step; a click on
  a cell walks her there, by a breadth-first search over the screen's
  cells) and finds her seven animal friends, who follow her to a picnic;
  every game has a new world, made by the program so that every free cell
  can be reached, and it is seen from above or through Kira's eyes (a
  raycaster as wdoom's, with a floor per cell and a sky). In Garden seeds
  are sown and watered into flowers; the garden is kept in the file
  `/ws/kira.sav` (a window's client has the window server's endpoint
  where the file server's was, so to write it the program looks `fs` up
  into that register and `ws` again afterwards). Paint has colouring
  pages whose regions are numbered in the data, so that filling one is a
  store into a table; Music a xylophone and songs. It draws as `wdoom`
  does (320 x 200 in slabs, scaled by a whole factor), but only when
  something changed; whole pictures are run-length coded a slab at a
  time. Its art is drawn by a script (`tools/kira-art.py`), its sounds
  are synthesised (`tools/kira-assets.py`), and both are in a data file,
  `/ws/kira.dat`. `kira demo N` plays recorded keys and clicks one tic a
  frame. `os/progs/kira.s`, `os/progs/kira/`, `os/progs/PLAN-kira.md`.
- **`sushi`**: SushiBelt, a conveyor-belt sushi bar. Three cooks stand
  behind a counter inside a belt that runs round them; customers sit
  behind the belt, and each wants a piece of sushi at a time (a bubble
  shows which, a bar under it their patience). The player gives every
  order to a cook (1 2 3, or a click on the bubble and then on the cook);
  each cook makes the orders in their queue and puts the plates on the
  belt, and a customer takes the piece they want as it passes, eats and
  pays the plate's price and a tip. A customer who waits too long goes;
  a plate that rides too long goes stale, and a stale plate sends its
  customer away without paying, unless it is swept off first (a click on
  it, or Z). The three cooks are fast at different things (Hiro at
  nigiri, Aiko at rolls, Taro even at both): a click on a cook's face in
  the bar, or I, opens their card, and a click on the money a card of how
  you earn; what a customer pays (price, tip, the pieces served in a row)
  rises over them. Two pages before the evening say how to play. An
  evening runs from 17:00 to 22:00 on a clock in the bar and ends with the
  results. From 18:00 to 18:40 and from 19:30 to 20:30 are rush hours
  (RUSH by the door, the clock on red): customers come in crowds. From
  the first rush on some order a set (two pieces on a black plate, made
  by one cook) and some are VIPs (a star: double pay, half the
  patience); the first rush opens a card that says so, and a click on
  the clock opens it again. The plates a customer has eaten from stand
  stacked beside them. What each evening takes goes into the till, and
  after the results a shop sells seven things for it, each once: a tea
  station (more patience), a rice cooker (quicker cooks), a fast belt, a
  chilled belt (plates fresh longer) and three new fish for the menu.
  Each day is a little busier. The restaurant is kept in
  `/ws/sushi.sav`; the title shows its day and till, and N there starts
  a new one. It draws as `kira` does (320 x 200 in slabs,
  scaled by a whole factor; the belt's slats are drawn by the program and
  move with the plates). Its art is drawn by `tools/sushi-art.py`, its
  sounds are synthesised by `tools/sushi-assets.py`, both in
  `/ws/sushi.dat`. `sushi demo N` plays recorded keys and clicks.
  `os/progs/sushi.s`, `os/progs/sushi/`, `os/progs/PLAN-sushi.md`.
- **`plat`**: Plat, a city-building game: a map of 128 x 128 cells seen
  from above, new land for every game (a river, lakes and woods from a
  seed), roads and rail (bridges over the water), power lines, zones for
  homes, shops and offices, and industry, police and fire stations, parks,
  coal and solar power plants and the bulldozer,
  paid for from a treasury; once a month power spreads from the plants
  breadth first, zones grow or decline by power, a road in reach and
  demand, the census counts residents and jobs, taxes and upkeep move the
  treasury; maps of pollution, crime, traffic, land value and the
  stations' cover (64 x 64 bytes each, in the arena) steer growth and can
  be shown over the town. The simulation, the tools, the budget and the
  file are code units of 2 KiB paged in by the kernel; the band sits
  above them, and the arena is split there (`csplit`) to lend it for
  DAMAGE. The town is kept in `/ws/plat-1.sav (one of four places)`, with its population, year
  and funds as attributes; buttons have tooltips (the window asks `ws`
  for the pointer's moves with no button held: CREATE mode bit 1). It
  draws XRGB8888 at the window's own size, with cells of 4 to 64 pixels,
  and only what changed: a tool's cells and their neighbours, a moved
  cursor, the whole map after a scroll; each piece is one DAMAGE
  rectangle, and the bar's numbers are drawn by the server's `wc_text`.
  The map is 32 KiB of 16-bit cells in the arena above the data file's
  far block; a cell is read and written with an 8-byte transfer. Its art
  is drawn by a script (`tools/plat-art.py`), its sounds are synthesised
  (`tools/plat-assets.py`), both in `/ws/plat.dat`. `plat demo N` plays
  recorded keys one tic a frame and reports the treasury, the date and a
  checksum of the map. `os/progs/plat.s`, `os/progs/plat/`,
  `os/progs/PLAN-city.md`.
- Any program can do the same through `os/lib/wsclient.s` and
  `os/lib/gfx.s` (surfaces, display lists, spans, text).
- `make ws-demo` runs the same renderers on the bare machine against a
  simulated 12-core system (`os/ws/wsdemo.s`, `fake.s`).

`ws`, `term`, `wmandel` and `wclock` are programs on the disk
(`os/progs/ws.s`, `term.s`, `wmandel.s`, `wclock.s`, built from the modules
in `os/ws/`).


### 2.9 Boot and disk

- Boot header (block 0): offset 44 u32 kernel far-image LBA, offset
  48 u32 far-image blocks (0 if none). `mkdisk -k kernel.stx` writes the
  kernel's SK_T3 section(s) as the far image (its `.far` section starts at
  offset 0 of the image).
- The boot ROM loads the far image into the load area at 0xF30000 (at most
  0xD0000 bytes) and gives core 0 a read+execute share of exactly that range
  in **c12** (other cores do not get it).
- The rest of the disk is a store (header offset 56 "STDB", offset 60 the
  page size, 4096 unless `mkdisk -p` says 1024 or 2048): pages 1 and 2 are
  its two meta pages, the kernel's images follow, then its trees and the
  files. The kernel does not walk trees: the newer good meta block names
  one page, the **boot manifest**, which lists the boot objects (`mkdisk
  -B`, by default `proc,dev,fs,blk,db`, files tagged `sys`: `/bin/db` is a
  program of the server's name) as {name[16], first page, bytes}, each
  kept in one run of pages; `u_disk` checks both checksums and loads the
  servers from it. `mkdisk` fails when a boot object is not among its
  files. `mkdisk -t tag,tag...` tags the files named after it (a tag name
  has no `/` and does not start with `-`); `-a name=value` gives them an
  attribute.
- Memory handed over by the boot ROM: c0 = [0, 15 MiB), and **c13 =
  [16 MiB, 48 MiB)**: system memory above the load area and below the
  framebuffer window; and core 0 also gets **c14 = the framebuffer window
  [48 MiB, 64 MiB)** (read/write).
- The kernel's use of the cluster store (T2, c1 from the boot ROM, of the
  size the platform table gives): [0, 32 KiB) the shared table (KST); the
  rest holds a copy of the kernel's code units (64 KiB, if they fit: not
  in the FPGA builds' 64 KiB T2) and is otherwise unused. T2 is a single
  256 KiB revocation granule, so it can only be revoked whole: it holds
  only what is the kernel's for good. If T2 is smaller than the KST, the
  KST takes T3's first 32 KiB instead.
- The kernel's use of system memory: [0, 32 KiB) unused (the KST's place
  without T2); [32 KiB, 64 KiB) the system core's own message buffers; the **arena
  pool**: [1 MiB, 15 MiB) and c13 = [16 MiB, 48 MiB) (on a machine with
  16 MiB, only the first), each made one revocable region at boot, of
  which core 0 keeps only the revokers and a bitmap of the 256 KiB
  granules. An arena is the first free run of granules that is long
  enough; core 0 cuts the revoker at its bounds, `crevoke`s the piece (a
  fresh capability; everything an earlier owner had there dies) and joins
  the revoker again, and does the same when the process ends. The
  framebuffer window is a revocable region of its own.
- Start-up: core 0 becomes the system core, sets up paging of its own code
  and calls the start-up unit: the shared table, a copy of it and a
  core-control capability for every worker, the arena pool, the directory.
  The workers become dispatchers and wait in `tany`. Then the servers, as
  in 2.1.


### 2.10 The network server (`net`) and its programs

TCP/IP is a server, `os/servers/net.s`, like `fs`, `tty` and `pipe`:

- **Starting it.** `net [ADDRESS]` (e.g. `net 10.0.0.1 &`) runs it; without
  an address it takes 10.0.2.15 on a NAT link, 10.0.0.n when the link
  suggests a host number n, else 10.0.0.1 (STATUS), and then follows the
  link's number (not on a NAT link, and not once an address is set by
  `ifconfig ADDRESS`): when the link suggests another n (a switch gave the
  machine another number), it takes 10.0.0.n and says so. It looks at most
  once a second, and only when it wakes for a packet or a request. `proc`
  creates a program named exactly `net` as the server of the lowest empty
  core, **alone on it** (it keeps the RX read in flight, like `tty`'s break
  read; flag "alone on its core" of CREATE). It registers "net", gets the
  interface's ports from `dev` (GETNET: only for the process registered as
  "net"), reads its resolvers from the file `resolv` (tagged `etc`: the
  first two addresses in it; `#` comments) and prints `net: 10.0.0.1, link
  up` (or `no link`). The first program that needs the network starts one
  (`net`, no address) if none runs (`net_init`, below), so `ping 127.0.0.1`
  works on a fresh boot.
  It needs a free core: with 8 cores it takes core 6 (multi-threaded
  programs then have one server-free core fewer).
- **The loop.** RECEIVE with a tag mask (the RX read) and a timeout (the
  next TCP or ping timer, from the clock in c7): a request, a packet or a
  timer, never a busy wait. Halting: the kernel's CANCEL completes the RX
  read with zeros (an all-zero header); `net` then stops reading.
- **IPv4**: one interface, static address (SETIP changes it), no routing
  (every address is on the link), no fragments, header checksums made and
  checked. Packets to 127.0.0.0/8 and to the interface's own address never
  reach the device: they go through a local queue (16 packets in the
  server's arena) and are handled as if received, so a machine can talk to
  itself with no link at all.
- **ICMP**: echo requests are answered; echo replies complete PINGs.
- **UDP**: sockets bound to a port; datagrams up to 1472 bytes, queued in
  the socket's 2 KiB ring with their sender.
- **DNS** (op 60 RESOLVE): A records over UDP port 53, a random ID from a
  fresh port, the question echoed back and checked; CNAME chains in the
  answer are followed (up to 8); no answer in a second: the second
  resolver, then each once more (-8 after four tries); NXDOMAIN: -4.
  Defaults 8.8.8.8 and 1.1.1.1 (`resolv`, `ifconfig dns A B`). Answers are
  cached for their TTL (an hour at most) in 16 entries in the server's
  arena; dotted quads and `localhost` need no query (the library already
  answers those itself).
- **Sockets**: 255 in all (TCP or UDP), for every process of the machine
  (ids 1..255: STAT's records give one a byte). Each has a 1 KiB receive
  ring (the window it advertises), a 1 KiB send buffer and a 256-byte
  record, all in the server's arena; the 1 MiB arena (832 KiB for the
  program) is what bounds them, at 2.25 KiB a socket. A record is copied
  into one of 8 slots in D-LS while a request, a packet or a timer works on
  it and written back after; walks over every socket (a segment's
  connection, a port, a free socket, the timers, a listener's connections,
  a process's sockets) read 24 bytes a socket kept in D-LS (state, flags,
  ports, address, owner, listener, timer) instead. Ring bytes go to and
  from the arena through a 1 KiB staging buffer, a segment or a datagram at
  a time.
- **TCP**: when no socket is free a
  socket in TIME-WAIT is taken over (so a listener keeps accepting a
  browser's quick connections); segments of at most
  1024 bytes (MSS option); in-order receive (out-of-order segments are
  dropped and acknowledged); the oldest unacknowledged segment is sent
  again after 250 ms, doubling up to 8 s, at most 8 times, then the
  connection is reset; a closed window is probed by the same timer;
  TIME-WAIT 500 ms; FIN-WAIT-2 gives up after 10 s; listen/accept,
  connect, half-close (CLOSE mode bit 0).
- **Ownership.** A socket belongs to the process that made it (ACCEPT: the
  one that accepted it); others get -1. `proc` sends `net` CLEANUP when a
  process ends (its sockets close) and CANCEL when one that catches
  interrupts is interrupted (its socket waits, PINGs and RESOLVEs return
  -2). `proc` has no register for `net`'s endpoint: it keeps the one
  CREATE gave it parked in the kernel and unparks it to send. Since `proc`
  waits for the answer, it sends only after `net`'s REGISTER mode 1 at the
  end of its start: from then on `net` makes no calls to `proc`.
- D-LS: 29,608 bytes of data with the library, measured (0x73A8: the
  sockets' keys and timers 6 KiB, 8 record slots, packet buffers, the
  resolver's names), under the 40 KiB data extent; the socket records (64
  KiB), rings and send buffers (510 KiB), the loopback queue and the DNS
  cache are in the arena.

**Requests** (endpoint from LOOKUP "net"; handle = socket id unless said
otherwise):

| op | name | in | out |
|---|---|---|---|
| 1 | READ | TCP: length = most bytes, mode bit 0 = do not block | bytes; 0 once the peer has closed and all was read; waits while nothing is there; -3 (mode bit 0); -1 after a reset |
| 2 | WRITE | TCP: the data | bytes taken (at least 1; the library writes the rest); waits while the send buffer is full; -1 if closed |
| 4 | CLOSE | mode bit 0 = only stop sending | 0. TCP: buffered data is sent, then FIN; the connection finishes on its own |
| 50 | STAT | handle = the first socket id (0: from the start), length = most records (0: 124) | the sockets in use from there in this page (at most 124: a message's 4032 bytes); the reply's mode word: the id the next page starts from (0: none left); data: u64 address, u64 device STATUS, u64 packets in, out, dropped, u64 socket slots (255), the two resolvers, then 32 bytes per socket (u8 id, state, protocol, flags; u16 local, remote port; u32 remote address, owner pid, bytes received not read, bytes not acknowledged, peer window, retransmissions) |
| 51 | SETIP | handle = address | 0 |
| 52 | PING | handle = address, length = payload bytes (<= 1400), mode = timeout (0: 1 s) | round trip in ticks; -8 |
| 53 | CONNECT | handle = address, length = port | socket id once established; -1 refused, -8 no answer, -6 no free socket |
| 54 | LISTEN | handle = port | socket id; -7 port in use |
| 55 | ACCEPT | handle = listening socket, mode bit 0 = do not block | the next established connection's id (now the caller's) |
| 56 | UDP | handle = port (0: any) | socket id; -7 |
| 57 | SENDTO | data: u64 address, u64 port, payload (length = 16 + payload, <= 1488) | payload bytes |
| 58 | RECVFROM | length = most bytes, mode bit 0 = do not block | bytes; data: u64 address, u64 port, payload; waits while none |
| 60 | RESOLVE | data = a host name, length = its bytes (<= 127) | its first IPv4 address; data: u64 count (<= 4), four u64 addresses, the canonical name (zero-terminated); -4 no such name, -8 no resolver answered |
| 61 | SETDNS | handle = the first resolver, length = the second (0: none) | 0 |

Addresses are u32 (a.b.c.d = a << 24 | ... | d). 36–38 from `proc` as for
the other servers (CLEANUP closes the pid's sockets, CANCEL answers its
waiting requests with -2). Op 59 is `dev`'s GETNET.

**The library** (`os/lib/sys.s`): `net_init` (LOOKUP "net" into **c6**,
starting the server if none runs), `net_connect`, `net_listen`,
`net_accept`, `net_shutdown`, `net_udp`, `net_sendto`, `net_recvfrom`,
`net_ping`, `net_stat`, `net_setip`, `net_aton`, `out_ip`, `net_resolve`
(name -> address; a buffer gets the count, the addresses and the canonical
name), `net_setdns`. TCP sockets are
**handles** (server register 6), so `sys_read`, `sys_write` and `sys_close`
work on them as on files and pipes; they are not passed to children.

**Programs** (hosts by name or a.b.c.d): `ping [-c N] [-s BYTES] HOST`
(`PING name (a.b.c.d)`, a line per reply with its round trip in ms, a
summary; until Ctrl-C or N requests; under `-N nat` the echo is real where
the host allows unprivileged ICMP, under `-N peer` the peer answers),
`host NAME` (its addresses, and the CNAME it is an alias for), `nc HOST
PORT` (send standard input, then print what comes back until the peer
closes; `-H`: without the half-close, for web servers that drop
half-closed connections; a refused connection is tried again for 10 s),
`nc -l PORT` (receive one connection), `nc -u HOST PORT` / `nc -u -l
PORT` (UDP), `tcpecho [PORT [COUNT]]` (a TCP echo server, port 7),
`ifconfig [ADDRESS | dns A [B]]` (also shows the resolvers, and on a
switch's LAN the machine's name: `lan  NAME.lan 10.0.0.N`), `lan [self]`
(the LAN's members, `10.0.0.N NAME.lan`, this machine's marked; `self`:
this machine's own; the switch, 10.0.0.62, answers both on UDP port 8766;
exit 1 when no switch answers within a second), `netstat` and `httpd`
(2.11).

**In the browser** (`site/play/net.js`, `lan.js`, `switch.js`,
`web/web.c`; the page's Network menu): *test peer* (`-N peer`: the built-in
peer and its names; every other DNS query is answered by the page over HTTPS
from Cloudflare's JSON API, else Google's, as a real DNS answer); a LAN,
where *+ Add a machine* starts more machines of the preset (each its own
worker, its own tab over the screen) and each joins a switch as the desktop's
`-N lan` does (`-N web`; the page says the hello and passes the packets):
*this page's machines* (a switch in the page, `switch.js`, the C switch's
rules; other names over HTTPS), *this page in all my tabs* (one such switch
for every tab of the page in this browser: the tab holding a Web Lock runs
it, the others reach it over a BroadcastChannel; when it closes another takes
over and every machine joins again), *a switch* (a WebSocket to a URL and
room the user gives, by default `ws://127.0.0.1:8766/`: the desktop's
`strata-switch`, so the page's machines and the desktop's are one LAN;
*Invite…* copies a link that opens the page on the same switch, which asks
before it connects); *relay* (`-N web,nat`: each packet is a binary
WebSocket message to a URL the user types, nothing by default;
`tools/netrelay` is that relay: the same NAT behind a small WebSocket server
on 127.0.0.1:8765, `-f HOSTPORT:GUESTPORT` for inbound).

**In Forth** (`lang/forth/README.md`, "Networking"): `net.fs` and `udp.fs`
give Strata Forth the same calls as words (`tcp-listen`, `tcp-accept`,
`tcp-connect`, `sock-read`, `sock-write`, `sock-close`, `udp-open`,
`udp-send`, `udp-recv`, `ping`, `ip>str`, `str>ip`), written in Forth on
one kernel word that sends a message, `(msg)`. Forth's c0..c7 are all in
use, so the endpoint is not kept: before each request `(msg)` asks `proc`
(c1) for it with LOOKUP (it arrives in c6, the far heap, which waits in c7
meanwhile) and drops it after the answer, a `proc` round trip per request.
`forth httpd.fs [PORT [COUNT]]` is an HTTP/1.0 server written with them
(port 8000, next to `httpd`'s 80; 2.11): GET and HEAD of the tag file
system, URL paths as tag paths, listings of tag paths, `index.html`, its
own home page `/www/forth.html` at `/`, and `/~ps` from `proc`'s INFO,
CORES and PS.

### 2.11 The HTTP server (`httpd`)

`httpd [-p PORT] [-c CONNS]` (`os/progs/httpd.s`, tagged `bin,net`) serves
the file system over HTTP/1.0 and 1.1: GET and HEAD, one response per
connection (`Connection: close`, no keep-alive). `httpd &` at the shell;
with the emulator's port forwarding (`-N nat,fwd=8080:80`) a browser on the
host opens `http://localhost:8080/`.

- **URLs are tag paths.** `/TAG/TAG/NAME` opens NAME through that path (the
  file must carry the tags, as `cat /TAG/TAG/NAME` would); `/TAG/TAG/` (a
  trailing slash) is a generated listing of the files carrying every tag
  (DIR; `-TAG` excludes, as in `ls`): name, size and the file's tags as
  links to `/TAG/`, and DIR's facets as links that narrow the listing
  (`/src/` links `/src/demo/`). `/` is the file named `index.html` (any
  tags) if there is one, else the listing of every file, which is always at
  `/~/`. `/TAG` without the slash, when no file has that name but the path
  is a tag path, is a 301 to `/TAG/`. `/~ps` is generated from `proc`'s
  INFO, CORES and PS: uptime, cores, processes, context switches and the
  KiB they moved. `%XX` is decoded; a query (`?...`) is ignored.
- **Responses.** `Content-Type` from the extension (`html`/`htm`, `txt`,
  `css`, `js`, `json`, `png`, `jpg`, `gif`, `svg`, `ico`; `s`, `fs`, `md`,
  `c`, `h` as `text/plain`; no extension: `text/plain` if the first chunk
  looks like text, else `application/octet-stream`) and `Content-Length`
  for files; generated pages end with the connection (no
  `Content-Length`). Files of any size go out in chunks of 4032 bytes, one
  `sys_read` and one `sys_write` each (the socket's 1 KiB send buffer paces
  them). Errors are small HTML pages: 400 (a malformed request line, a bad
  `%XX`, a path over 256 bytes), 404, 405 (other methods; `Allow: GET,
  HEAD`).
- **Connections.** No connection open: `httpd` blocks in ACCEPT. Some
  open: it polls them (non-blocking READ and ACCEPT, a 5 ms sleep when
  nothing happened), up to CONNS at a time (1..3, default 3; `net` has 255
  sockets in all, the listener takes one, and a socket in TIME-WAIT is
  reused when none is free). A request is complete at the blank
  line after its headers (or when the client half-closes); only the
  request line and the last bytes are kept once 1 KiB has arrived, so
  headers of any length are fine. A connection that sends no complete
  request in 10 s is closed. A response is written to the end before
  other connections are read again; after it `httpd` closes, so its side
  of each connection spends `net`'s 500 ms TIME-WAIT on a socket.
- **Log**: a line per request on standard output, `METHOD TARGET STATUS
  BYTES` (BYTES: the body sent), before the connection is closed.
- **The site** on the disk is tagged `www`: `index.html` (about the
  machine, with links to the tag listings, some sources and `/~ps`) and
  `style.css`, which the generated pages use too. A file written under
  `/www/` is at that URL at once.
- D-LS: 31,280 bytes of data with the library (the response buffer, a
  4 KiB buffer shared by DIR records, file chunks and PS records, the tag
  tables, 3 KiB of requests); code: 12.3 KiB of the 32 KiB I-LS.

### 2.12 The editor (`vi`) and the file navigator (`nav`)

`vi [FILE]` (`os/progs/vi.s`) edits a file in the manner of vi, on the
console (an ANSI terminal: `make boot`, the browser's terminal) and in a
`term` window (`make boot-ws`, Alt+Enter), with Strata assembly, Strata
Forth, C, Stratalk and Prolog in colour. FILE is a path (`/src/hello.s`, or a name under the current
tag path); one that does not exist is created by `:w`. The screen is the
text, a line a row (a long line scrolls the view sideways), and a status
line: `-- INSERT --` (or `-- VISUAL --`, `-- VISUAL LINE --`, `-- VISUAL
BLOCK --`), the file name, `[+]` when modified, line,column;
messages and the `:` and `/` lines take its place.

- Moving: `h j k l` and the arrows, `w b e`, `0 ^ $`, `gg G`, `NG`, `%`,
  Enter `+ -`, Space, Backspace, Ctrl-D / Ctrl-U (half a screen), Ctrl-F /
  Ctrl-B (a screen), Home/End, PgUp/PgDn. A count repeats or scales: `5j`,
  `3dd`, `2dw`, `d3w`.
- Inserting: `i a I A o O`; in insert mode Enter splits the line,
  Backspace and Delete erase, the arrows move; Esc or Ctrl-C ends it.
- Changing: `x X r D C s S J`, `d c y` with a motion (`dw cw d$ c$ dG y3j`
  ...) or doubled for lines (`dd cc yy`), `Y`, `p P` (characters into the
  line, or lines below / above), `u` (undo, many levels), Ctrl-R (redo), `.`
  (the last change again: its keys are replayed). A motion to another line
  makes `d c y` linewise when it is a line motion (`j k G gg`); a character
  motion that leaves the line stops at its end or start (`dw` on the last
  word, `cw` changes to the end of the word).
- Visual mode: `v` (characters), `V` (lines), Ctrl-V (a block) select from
  the cursor to where the motions take it (every motion and count, Ctrl-F
  and the rest, `/ ? n N`); `o` goes to the other end, `v V` Ctrl-V change
  the kind (the same one again, Esc or Ctrl-C end it). The selection is in
  reverse video over the text's colours (a selected newline: a cell after
  the line). Its operators: `d x` (`X D`: the lines; `D` on a block: to
  the ends of its lines), `c s` (`S R C` likewise), `y Y`, `> <` (a tab
  before each line, or one tab or up to 8 spaces away; vi has no
  shiftwidth: a level is a tab, vi's default, and a count shifts that many
  levels), `~ u U` (case), `J`, `r` and a character (every selected byte),
  `p P` (the register in the selection's place; the register stays), `:`
  (the command line with `'<,'>` typed), and on a block `I` and `A` (the
  text typed before or after the block on each of its lines; `A` after `$`:
  at the ends of the lines, short lines padded with spaces) and `c`.
  Characters yanked over lines are put back with the line split (`p P`);
  a block is put as a block, at the cursor's column on its line and those
  below. Each operation is one change for undo, and `.` does it again on
  as many lines and bytes (columns) from the cursor. `gv` selects the last
  selection again, whose ends are the marks `'<` and `'>` (`'<` and `` `< ``
  are motions too). In a `term` window vi asks for mouse reports (ESC [ ?
  1000 h): a click puts the cursor there, a release elsewhere selects from
  the click to it (`term` reports presses and releases, not the moves
  between, so the selection shows when the button comes up), the wheel
  scrolls three lines.
- Searching: `/text` and `?text` (plain text), `n`, `N`; the search goes
  round the end of the file and says so.
- `:w`, `:w NAME` (the buffer keeps its name unless it had none), `:q`,
  `:q!`, `:wq`, `:x` and `ZZ` (written only if modified), `:e NAME`, `:e!`,
  `:N` (line N), `:set nu` / `:set nonu` (line numbers), `:syntax on` /
  `:syntax off`, `:d` and `:y` (lines). A range before a command: `N`,
  `N,M`, `%`, `.`, `$`, `'<`, `'>` (`:'<,'>d`); alone it goes to its last
  line; `:'<,'>w NAME` writes those lines to NAME (to the buffer's own
  file only with `!`). Ctrl-L asks the terminal its size and draws everything
  again; Ctrl-G shows the file and its size.
- **Highlighting.** `.s` is Strata assembly, `.fs` Strata Forth, `.c` and
  `.h` C, `.st` Stratalk, `.pl` Prolog (Stralog); another name is plain
  unless the file carries the tag `src` (assembly) or `forth`.
  The rules are the site's (`site/hl.js`): for assembly, comment lines and
  `;` `#` `//` comments, labels, `NAME =` and CAPITALS, mnemonics by
  category (ALU, memory, branch, transfer, capability, system, paging,
  pseudo-instructions), directives (a word starting with "."), x and c
  registers and transfer tags, CSR names after `csrr` / `csrw`, numbers,
  strings and characters; for Forth, `\` and `( )` comments (a `(` comment
  may run over lines: the state at the start of each row is kept, and a
  change that alters it draws the rows below), `:` `;` and the defining
  words with the names they define, control words, the Strata words,
  numbers, strings and locals. The keyword tables are generated at build
  time (`tools/vi-syntax.py` -> `build/vi-syntax.s`) from the sources the
  site uses: `asm/sasm.c` and `lang/forth/README.md` through
  `tools/web-code.py`, and `site/hl.js`'s Forth word lists. The site's
  colours (`site/hl.css`) are mapped to the 16 SGR colours: comments 90,
  labels 97, constants 92, ALU 96, memory 94, branches 95, transfers 33,
  capabilities 93, system 31, paging 91, pseudo 36, directives 34, x
  registers 37, c registers 93, CSRs 91, numbers 32, strings 35; Forth
  definitions 31, names 97, control 95, defining words 34, Strata words 33,
  locals 93.
- **C.** Comments, `/* */` (it may run over lines) and `//`, 90; a
  preprocessor line's `#` and directive name 34 (and an `#include`'s
  `<name>` as a string); statements (`if else for while do switch case
  default break continue goto return`) 91; the other keywords (`static
  const struct typedef sizeof` ...) 93; types 96: C99's (`void char short
  int long float double signed unsigned _Bool _Complex _Imaginary`) and the
  typedef names of `cc`'s headers (`size_t`, `uint8_t`, `FILE`, `va_list`,
  `bool` ...); strings and characters 35, their escapes (`\n`, `\101`,
  `\x41`) 33; numbers (pp-numbers: `0x1Fu`, `1.5e+3`, `.5`) 32. Case
  matters, as in C. The keywords are `cc`'s (`lang/cc/cc.c`'s `kw_names`)
  and the type names its headers', both read by `tools/vi-syntax.py`.
  `:syntax off` and `:syntax on` work as for the others.
- **Stratalk** (`site/hl.js`'s `stLines`). Comments `"..."` 90 and strings
  `'...'` 35 (both may run over lines; a doubled quote is inside); `$c` 35;
  symbols (`#name:`, `#'text'`, `#+`, `#(`) 92; numbers (`16r1F`, `1.5e-3`)
  32; keyword message parts (`at:` `put:`) 95, the control colour; `self
  super nil true false thisContext` 34; names that start with a capital
  (classes) 97; block arguments (`:x`) and `| temporaries |` (first on a
  line) 93; `^`, `:=` and `>>` 31.
- **Prolog** (`site/hl.js`'s `plLines`). Comments, `%` and `/* */` (which
  may run over lines), 90; the atom that starts a line (a clause's head,
  quoted or not) 97; variables (a capital or `_` first) 93; `:-` `-->` `?-`
  and `!` 31; control (`-> ; \+ call catch throw findall bagof setof forall
  once ignore not true fail false halt repeat between`) 95; the common
  builtins (`is assert retract functor arg atom_codes write format length
  append member sort ...`) and the comparison and arithmetic operators
  (`= == \== =.. =:= =\= < > =< >= @< @>` ...) 34; other quoted atoms 92;
  strings 35; numbers (`0'c`, `1.5e+3`) 32. The two word lists are the
  site's (`ST_PSEUDO`, `PL_CTL`, `PL_BI`), read by `tools/vi-syntax.py`.
- **Comments over lines.** Whether a row starts inside a comment (Forth's
  `(`, C's and Prolog's `/*`, Stratalk's `"`) or a Stratalk string depends
  on every line above it. vi keeps that state for the rows on the screen,
  for the last top line it worked out, and for every 16th line of the
  first 32768 (two bits each; `vi.fs`: of the first 16384); a change to a line forgets the
  states below it, and the states of the lines it passes are kept again as
  it scrolls. A top line far from the last one is worked out from the
  nearest kept state above it (15 lines at most), not from the start of
  the file; only the first visit of a part of the file scans it (about
  2 M instructions for the first 3000 lines of `cc.c`). A change that
  alters a row's ending state draws the rows below it.
- **Screen size.** vi moves the cursor to row 999, column 999 and asks
  ESC [ 6 n; an ANSI terminal (and `term`, 2.6) answers ESC [ row ; column R
  with where the cursor stopped. Without an answer within 0.2 s, or when a
  key comes first (a script), it is 80 × 24 (at most 62 × 250 are used).
  Ctrl-L asks again; an answer is taken whenever it comes. A window that
  changes size is not noticed until Ctrl-L.
- **Keys.** The console delivers a key's bytes one at a time, so an Esc is
  told from an escape sequence by time: a `[` within 30 ms (vi polls with
  READs that do not block, which have `tty` read one byte ahead) makes a
  sequence (the arrows, Home, End, Delete, PgUp, PgDn).
- **Drawing.** Only what changed is sent: the rows of lines that changed
  (and the rows below when lines come or go), the status line, the
  cursor; the cursor is off while a frame is drawn. A colour is sent only
  where a non-blank byte needs another one than the one in effect (blanks
  keep it, and two classes with one colour are one), and a row that ends
  in a colour resets it. A scroll draws the
  text rows again: the console's and the window's terminals share no
  cheaper way to scroll (`term` redraws every row of its grid on a scroll
  anyway). On exit the screen is cleared.
- **Where the text lives.** In far memory (the arena), moved with
  transfers; the D-LS holds one 2 KiB chunk, the line being edited and the
  screen's state. Arena [0, 512 KiB): the text, in 256 chunks of 2 KiB,
  each a run of whole lines with their newlines, in the order of a chunk
  table (store number, bytes, lines) in the D-LS; a full chunk is split
  where a line goes in, an emptied one is freed, and a small one takes in
  the next. [512 KiB, 736 KiB): the undo history, a record per change (the
  first line, the old lines and the new ones, the cursor before it); the
  oldest records go when it is full. [736 KiB, 832 KiB): the register
  (what `y d c x` took).
- **Limits.** About 500 KiB of text (a file that does not fit is cut
  short, and vi says so); lines of 1000 bytes at most (a longer one is
  split when the file is read); 96 KiB in the register; a change bigger
  than the 224 KiB history cannot be undone (the history before it goes).
  Every line is written with a newline after it.
  No counts on inserts, no `f t`, no marks but `'<` and `'>`, no named
  registers, no regular expressions (and so no `:s`), no text objects.
- **In Forth.** `forth vi.fs FILE` (or `include vi.fs` at the Forth prompt,
  then `vi FILE`) is the same editor written in Strata Forth
  (`lang/forth/vi.fs`, with `vi-text.fs` and `vi-edit.fs`; the README there
  has the details): the same keys, modes, highlighting (C too) and
  screen; given the same keys it writes the same files, and it draws the
  same C frames (`tools/test-vic.sh -f`) and visual mode's
  (`tools/test-viv.sh -f`). Its code (about 68 KiB) is several
  times a program's I-LS: like everything Forth compiles, it is in code
  units the dispatcher pages into Forth's code cache (the units above, and
  the README's "Code paging"). Its text is in Forth's far heap:
  400 KiB of text at most, 96 KiB of undo history, 48 KiB in the register;
  `.` repeats up to 64 keys. Its keyword tables come from the same generator
  (`tools/vi-syntax.py` -> `vi-syntax.fs`). Every start compiles it (about
  6 M instructions); a 333 KiB file takes about 1.3 times vi's instructions
  to open, a key in normal mode about the same.

#### The file navigator (`nav`)

`nav [-e EDITOR] [-s TEXT] [LEFT [RIGHT]]` (`os/progs/nav.s`, plan and
measurements in `os/progs/PLAN-nav.md`) is a two-panel file navigator in
the manner of the Norton and Midnight Commanders, for the tag file system,
with a search across the whole disk as one types. Like `vi` it is a
full-screen text program: it runs on the console, in a `term` window and in
the browser's terminal, and asks the terminal its size the same way.

- **Panels.** Each shows a directory, a tag path (LEFT defaults to the
  current one, RIGHT to `/`): `..`, the subdirectories (the other tags of
  its deeper directories' files; at a root every tag), the files with their
  sizes, and at `/` the snapshots as `@NAME` directories, read-only. A
  search's panel has a third column, each file's directory. The bottom
  line of a panel names the path of the entry at the cursor.
- **Keys.** The arrows, PgUp, PgDn, Home, End; Tab the other panel; Enter
  into a directory (a file: the viewer); Backspace up; Insert or Ctrl-T
  marks a file. F1 help; F2 gives the marked files (or the cursor's) the
  other panel's tags too: each moves to the directory of both (RENAME);
  F3 the
  viewer (text or hex: `h`); F4 runs `vi` on the file (`-e` names another
  editor) and lists both panels again when it ends; F5 copies into the
  other panel's directory (a new file; the question offers `a`, F2's
  tagging instead, so that the choice is in view); F6 moves or renames
  (RENAME to a path typed, the other panel's directory at first); F7 makes
  a directory: a tag given to the files (a directory exists while a file
  is in it); F8 deletes after a question, and for a panel that is a
  directory offers `t`, taking the directory's last tag away instead (UNTAG:
  the files go up a level); F9 or Ctrl-Q shows the cursor's file in the other panel (its
  path, size, directories and first lines, or hex); F10 quits. Esc and then
  a digit is that F-key. The mouse: a click puts the cursor on an entry (a
  second click opens it), the wheel moves it, a click on the bar is that
  key (SGR mouse reports, ESC [ ? 1000 h and 1006 h, which xterm.js sends
  and `term` sends for programs that ask).
- **The search.** Any other printable key starts it, in the active panel,
  which then lists what was found and works as a listing (Enter, F3, F4,
  F5 ...; the third column names each file's directories, the first one
  being where Enter and the operations find it). Plain text asks FIND for
  the names that begin with it (one seek per directory, shown at once),
  then adds the directories whose names hold it and the files whose names
  hold it anywhere (FIND part by part; a key typed meanwhile ends that and
  starts the search again). Text with `/`, `=`, `<` or `>` is a path with
  terms, QUERY over every file: `lang=asm`, `size>9000`, `/src/ls*`.
  Ranked: the name itself, then directories and files that begin with the
  text, then the others, shorter names first. The command line shows how
  many were found and how long the first results and all of them took. Esc
  or an emptied text ends it. `-s TEXT` starts with one (run to its end).
- **The command line.** Ctrl-X switches what typing does: the search, or
  a command line under the panels (`/src$ `), as in the Midnight
  Commander. Enter runs the line with `sh -c` in the active panel's
  directory (nav's own current directory is set to it first; a snapshot's
  or a search's panel: `/`), the output stays on the screen until a key,
  and both panels are listed again. Ctrl-F puts the cursor's path into
  the line; Backspace on an empty line goes up a directory; Esc empties it;
  Enter on an empty line opens the cursor's entry. Ctrl-X goes back to the
  search.
- **Memory.** The panels' entries (each as long as its name and its
  directories make it), their order and the sort's other half, and the
  tags' names are in an extra arena from `proc` (MORE), 1 MiB at first.
  When one of these areas fills, nav asks for an arena with room for it at
  twice its size, copies the areas across and gives the old one back
  (LESS); so it takes memory as listings need it, and the kernel frees it
  when nav ends. A search that matches every file of a 10,140-file disk
  (10,002 entries) runs in it. The viewer keeps 768 KiB of the file in its
  own arena and reads the part that is shown when it is not there (READ has
  no seek: what comes before it is read and dropped), so a file of any size
  can be viewed; the quick view reads the first 64 KiB.
- **Measured** on a disk of 10,140 files in about 80 directories (machine
  time, `-T virtual`): a name that begins with the text, 13 to 23 ms to the
  first results; the full scan for names that hold the text, 220 to 350 ms (it
  reads every record: there is no index of parts of names), in parts of
  about 8 ms between which keys are read. Under the JIT on the host's time
  the same search for `kernel` (693 found) takes 0.9 ms and 47 ms.
- **Limits.** Only memory: a listing or a search stops (and says `+`) when
  `proc` has no more to give. A path's own tags are kept up to 32 (a path
  is at most 120 bytes). The snapshots listed at `/` are the ones SNAP's
  list answers in one message (100).

### 2.13 Guests: co-existing OSes at whole-core granularity

StrataOS can hand a bundle of its worker cores to a **guest**: a second
operating system that runs on those cores, in supervisor mode, beside
StrataOS. The guest is not trusted. It reaches only what it was given, and
StrataOS can end it at any time and get the cores back clean. There is no ISA
change for the grant itself; two small, general ISA additions make *ending* a
guest sound (below). Code: `os/kunits/guest.s` (the kernel units), the system
endpoint ops `GSTART`/`GSTOP`/`GINFO` (`os/kunits/ops.s`), `proc` ops 40/41/42
(`os/servers/proc.s`), the `guest` shell command (`os/progs/guest.s`), and
demo/test guest images (`os/guests/`).

#### The grant

`guest [-d] [-p] <image> [cores] [MiB]` asks `proc`, which gets an arena from the
kernel (`MEMORY`), loads the guest image (a bare STX: a disk file tagged
`guest`, named `<image>` or else `<image>.g`, so `guest forth` finds
`forth.g` beside the StrataOS program `forth`) into the top of it, and calls
the kernel's `GSTART`. The kernel:

- takes N free worker cores out of its own scheduling (it chooses a run of
  cores that hold no StrataOS thread — empty cores — and marks them `CF_GUEST`
  so placement skips them and `k_wake`/`k_ring` leave them alone);
- gives the guest, through a defined boot protocol, exactly:
  - **an arena** (its memory, sized by the request), which is **one revocation
    domain**: it is cut from the pool with `cdom` and every capability derived
    from it dies when the domain is revoked;
  - **a console endpoint** to the `tty` server (read and write) — see the
    console choice below;
  - **a read-only clock** (the timer's `NOW`/`FREQ`), cut from the device root;
  - **core control over its own cores only** (`[8·base, 8·(base+N))`,
    write-only), so it can run its own workers but can never touch a StrataOS
    core;
  - **nothing else**: no KST, no device root, no core control over StrataOS, no
    endpoint to `proc` or to the kernel.

**Why a console endpoint, not the raw console device.** The raw console
*output* port is copyable and several cores already hold it, so handing the
guest a copy would be sound for output. The console *input* port, however, is
owned exclusively by the `tty` server (which is `F_SOLO` on its own core and
keeps a read in flight); a second reader would race it for keystrokes. One
endpoint to `tty` carries both directions through the channel StrataOS already
gives its own programs, with line discipline, and makes the guest no more
privileged for I/O than a StrataOS process — the simplest sound choice. The
guest talks to `tty` with raw `csend`/`ctake` on the endpoint (it is a
supervisor, so it does not use `svc`); StrataOS routes and confines those sends
(below).

#### The console: input goes to one side at a time

A guest's requests carry its guest id (240..255; process pids are 4..239) as
their pid, so the `tty` tells them apart. Output is written as anyone's.
**Input** goes to one side at a time, StrataOS's processes or one guest:

- `guest <image>` (without `-d`) starts the guest and then **attaches** the
  console to it: a tty request (`ATTACH`, op 20, handle = the guest id) that
  the `tty` answers only when the console comes back. Meanwhile only that
  guest's `READ`s are answered; the shell's `READ` waits (the shell is
  waiting for `guest` anyway). `guest attach <id>` attaches it again later.
- The console comes back to StrataOS when **Ctrl-]** is typed (the `tty`
  echoes `^]`), when the guest `CLOSE`s the console (Forth's `bye`), when the
  guest is stopped (`proc` sends the `tty` a `CLEANUP` for the guest id), and
  when the `guest` command is interrupted (Ctrl-C ends it) or ends (`CANCEL`
  / `CLEANUP` for its pid). `guest` then says how it came back.
- While StrataOS has the console, a guest's `READ` waits in the `tty` (it is
  never answered with what the shell's user types), and while a guest has it,
  StrataOS's do. The `tty` reads input only while a reader *whose side has
  the console* waits, so nothing typed for one side is read ahead for the
  other.
- Only a StrataOS process may attach the console, and only one guest has it
  at a time (`-7` otherwise). A guest cannot take it: its `ATTACH` is refused
  (`-1`), and its `READ` is answered only while the console is attached to it.

The scripted tests and `os/guest-demo.txt` start their output-only guests
with `-d` (detached), so the shell keeps the console.

#### The boot protocol

The arena is split in two: the writable low part `[0, imgoff)` is the guest's
memory (relative core 0's `c0`); the high part `[imgoff, size)` is the image
plus a small **guest platform table** and is handed to every guest core as a
read+execute share (`c5`) so each core can load its own Local Stores. The
platform table (at `size − 0x1000`, inside the shared region) holds a magic,
`corebase`, `corecount` and `imgoff`.

Each guest core is woken out of StrataOS idle by a gift — a **loader** code
unit (`u_gload`) that the kernel's dispatcher (`w_guest`) copies into the I-LS
and jumps to. First the core is **scrubbed** of everything StrataOS kept on
it, which a supervisor-mode guest could otherwise take: the loader, while the
dispatcher is still resident, empties every save-table entry (a StrataOS
worker keeps the KST, core control over *every* core, the device root and the
console output there; there is no instruction that empties an entry, so each
is taken out — a linear capability leaves its entry — and overwritten with a
copy of the read-only clock, which the guest is granted anyway) and every
capability register, and zeroes the D-LS (the dispatcher's variables and the
saved registers of processes that ran on the core) but its own scratch page.
The loader then `ctake`s, in order: the image share (`c5`), the
console endpoint (`c1`), the clock (`c2`), core control (`c3`), and — on
relative core 0 only — the writable arena (`c0`). It reads the platform table,
sets `corebase`/`corecount` (so the guest sees itself as an N-core machine,
`coreid` 0..N−1, `ncores` = N), copies the image's sections into the core's
Local Stores (and, on core 0, the image's T3 section into the writable arena),
and jumps to the image entry in supervisor mode. A multi-core guest's workers
then wait for its own core 0, exactly as a bare-metal program does.

#### Ending a guest, and the two ISA additions

`guest stop <id>` (kernel `GSTOP`) revokes the guest's arena domain — one
`crevoke`, after which **everything the guest holds or lent out is dead**
(its memory, the message buffers it lent to `tty`, any block-device buffer it
submitted) — and then **resets each of its cores** and re-provisions them as
StrataOS workers. A guest that is halted by itself (`bye`) is reclaimed the
same way: the reset un-halts the core.

Reclaiming a *supervisor-mode* core needs two things the base ISA could not
do, so two small, general additions were made to the ISA and the platform
(emulator `emu/emu.c` and its JIT, the RTL `rtl/`, the debug engine; conformance
tests `conformance/tests/reset.s` and `blkpair.s`; the guest session runs in
lockstep on the emulator and the RTL, `tools/compare-boot.sh` with
`os/guest-demo.txt`):

1. **A core-control reset request.** A `tput` through a core-control
   capability that writes a doubleword with **bit 1** set (bit 0 is the
   existing stop request) resets the target core. Unlike a stop request, a
   reset is taken *in any mode*, so a supervisor that will not yield is stopped
   anyway, also by a halted core. A reset clears the core's registers,
   capability registers and save table, inbox, overlay map, transfer tags
   (device reads still waiting are abandoned), and CSRs, reloads the boot ROM
   (the first 4 KiB of each Local Store, from the boot image; the rest of both
   stores is cleared), and restarts it at the boot ROM entry (pc 0) in
   supervisor mode with the reset capabilities — as at power-on. It runs the
   boot ROM's secondary path and waits for core 0 to re-give it the OS shares,
   so core 0 re-provisions it like any worker. Who may issue it: a holder of
   core control over that core (the same right as a stop request). The inbox
   is emptied when the request arrives, so the gifts core 0 makes after its
   `tput` reach the restarted core; in hardware the restart takes 8192 cycles
   (the Local Stores are rewritten a doubleword per cycle from a 4 KiB ROM per
   store), and those gifts wait in the inbox meanwhile.

2. **The block device pairs a buffer only with a command from the same core.**
   The device records the submitting core of each queued command and pairs it
   only with an inbox buffer whose sender is that same core; a buffer whose
   sender has no pending command is an orphan (a stray gift, e.g. from a
   hostile guest) and is returned to its sender, from the device's node,
   rather than slipped under another core's command; a buffer always goes back
   to the core that lent it (the command's old "reply core" byte is ignored).
   A gift to the device waits for the giver's earlier device writes, so a
   command and its buffer always meet. This closes the one receiving-side channel a
   supervisor guest could otherwise abuse: without it, a guest could `cgive` a
   buffer into the block device's queue and have it paired with `fs`'s next
   command, corrupting `fs`'s I/O.

#### The isolation argument, and its limits

What a guest can *reach* is bounded by the capabilities it holds: a revocable
arena, a `tty` endpoint, a read-only clock, and core control over its own
cores. It holds no capability to any other memory, core or device, and no
instruction forges one, so every out-of-grant access faults
(`os/guests/ghostile.s` tries several and each is refused; it also checks that
no capability register but its grant holds anything and that every save-table
entry is empty or a copy of its clock — before the scrubbing above it found
the KST in c9, and core control over every core and the device root in the
save table).

What a guest can *send* is not bounded by its capabilities alone, because a
supervisor-mode `cgive` reaches any core's inbox and `cmkep` mints an endpoint
to any node. StrataOS therefore confines the guest on the **receiving** side:
a worker's dispatcher and core 0 drop everything arriving from a guest core
except a 4 KiB request to a server the guest was explicitly given (`G_GALLOW`),
and accept at most one such request outstanding (`G_GOUT`), so a guest can
never make a StrataOS core wait on its full inbox; the sender pid stamped on a
request is taken from the buffer's arena by the receiver, so it cannot be
forged; and the block-device rule above closes the device channel. Revoking
the arena kills every buffer the guest lent to a server, so a server holding a
guest's request when the guest is killed simply finds a dead capability.

**Known limit (availability, not integrity).** The block device gives an
orphan back by an ordinary gift, and a gift waits for room in the receiver's
inbox (two per sender). A guest that sends the device three orphans and never
takes them back therefore stalls the device until it does, or until StrataOS
stops it (the reset empties its inbox and the device carries on). It cannot
corrupt anyone's I/O this way, only delay it; dropping an orphan the lender has
no room for would close this, at the price of one more device rule.

**Known gap (user mode is not bounded in the Local Store).** Neither the
emulator nor the RTL checks the privilege mode on D-LS loads/stores or on the
Local-Store ranges of `tget`/`tput`/`tgetx`. A StrataOS *user* program can
therefore read or write the dispatcher's own area (D-LS `0xA000..0xDFFF`:
thread records, saved registers) and overwrite the dispatcher's code in the
I-LS with `tgetx` — i.e. take over its core in supervisor mode. This gap is
*within* a core, between StrataOS's dispatcher and the user programs that share
that core. It does **not** apply between StrataOS and a guest, because a guest
gets *whole cores*: there is no StrataOS dispatcher on a guest's core to
corrupt, and the guest cannot reach any other core's Local Store (it has no
far capability to it, and its `cgive`s are filtered on arrival). So a guest can
do anything it likes *inside its own cores and its own arena* and nothing
outside them; it cannot read or write StrataOS's memory, drive StrataOS's
devices, disturb StrataOS's cores, or outlast a `GSTOP`. The within-core grain
— a guest OS confining its *own* user-mode children on a shared core — is the
next step, and needs the Local-Store protection discussed in the design notes
(per-LS user-window bounds; see the report).

#### Forth as a guest

The bare-metal Strata Forth runs as a guest unchanged but for a small platform
layer, `lang/forth/guest/` over `lang/forth/bare/` (lang/forth/README.md, "As
a guest"): `guest forth 2 16` boots `forth.g` on 2 cores with a 16 MiB arena
and gives it the console. Its stub moves the granted capabilities to the
bare-metal places (console endpoint c2, clock c3, core control c4); plat_init
cuts the arena into the kernel's MiB, message buffers, the job board (made
atomic; there is no cluster store), worker pages and the far heap; `key` and
`emit` are tty `READ` (cooked: the tty echoes and edits) and `WRITE` sent by
hand (`csend c5, c2`, then `crecv c5, c2`, which takes only from the tty's
node, so a worker's doorbell is not mistaken for the answer), one 4 KiB buffer
per core as the receive-side filter wants; `ms` watches the clock's `NOW`;
`bye` closes the console and halts. The multicore words, `demos/multicore.fs`
and `demos/tiers.fs` run on its own cores; `demos/gfx.fs` cannot (no
framebuffer, no device space), nor can files or the network.
`tools/test-guest.sh` runs a session (arithmetic, a word on the worker,
multicore.fs, Ctrl-], `guest attach`, `bye`, `guest stop`, the cores reused).

#### StrataOS as a guest

StrataOS itself runs as a guest: `guest -p strataos 6 24` boots the image
`strataos.g` (the kernel and a RAM disk, `tools/mkguestos.py`; the disk's
contents are `os/guests/strataos/` and a few programs, see the Makefile) on 6
cores with a 24 MiB arena and gives it the console. Its kernel, servers and
shell are the ones the host runs; what they need from devices a guest does not
have is stood in for as follows (`os/kunits/gmode.s` has the kernel's side):

- **What it is.** The image is `kernel.stx` itself, so the host's loader puts
  the kernel's code and data into each core's Local Stores and jumps to
  `kentry`, which tells a guest by its `c3`: core control over the guest's
  cores (based at `8 * corebase`) instead of the device root (based at 0). Core
  0 then makes a share of the code units (the image's far section, which the
  loader copied to the start of its memory) and puts the clock where the device
  root and the console would be; there is no platform table to read (the
  number of cores is the guest's window, the save table's and overlay map's
  sizes come from the host's, through the loader's `a1`), no T2 (the KST goes
  into memory), no framebuffer, pointer, network or sound.
- **Revocation.** StrataOS gives each process an arena it revokes when the
  process ends, which needs a revocation domain (`cdom`); but a guest's memory
  is revocable already (the host revokes it at `guest stop`), and `cdom` takes
  no revocable capability. So the host revokes for it. With `-p`, `GSTART`
  makes the arena three revocation units: the guest's own memory (the first 4
  MiB, `GN_LOW`: the code units, the KST, core 0's buffers, the RAM disk), the
  **pool** (from there to the image), and the image region. The guest's core 0
  revokes a range of the pool by lending the host's core 0 a buffer (`u_ghrev`,
  op `GH_REVOKE`: the range's offset and length, whole 256 KiB granules); the
  host revokes it (a revocation touches only the units in the range, all
  inside the pool) and gives back the fresh capability for it, then the buffer.
  Two gifts to a guest's core must not make the host's core 0 wait: it takes
  such a request only on the buffer the guest used first, which the guest can
  lend again only once it has taken both gifts back. Nothing outside the pool
  is touched; `guest stop` revokes the whole arena as for any guest.
- **Time.** The timer has one `DEADLINE` and its `WAIT`, the host's. The
  guest's core 0 has only the clock, so instead of waiting on the timer it
  looks at its inbox and the clock in turn (`u_gwait`): its core is always
  busy. Ticks, preemption and timed waits work as on the host.
- **The disk.** A RAM disk: a section of the image (an ordinary `mkdisk` disk)
  that the loader copied into the guest's memory. The kernel reads its boot
  objects from it; `dev` asks the kernel for it (`GDISK`) when `fs` asks for the
  disk, and `fs`, seeing memory instead of a device window, copies blocks
  instead of submitting commands. It is the guest's alone and is gone when the
  guest stops.
- **The console.** `dev` gives `tty` the endpoint to the host's `tty` (`GCON`)
  instead of the console's ports, and `tty` passes its programs' `READ`s,
  `WRITE`s and `CONMODE`s on, one at a time; the host's `tty` answers the
  guest's reads only while the console is attached to it, and the console's
  one mode is the guest's meanwhile (the host's shell sets its own again
  before it reads a line). The kernel's own lines (the banner, a fault) go the
  same way, and `halt` in the guest closes the console when its cores have
  stopped, so the console comes back to the host's shell (`guest stop` then
  takes the cores back). The host's dispatcher answers on a core outside the
  guest's window, which `cpoll` does not show: a guest's dispatcher takes such a
  gift when `tany` says the inbox holds one and `cpoll` shows none.
- **Core numbers.** Endpoints name physical nodes, but the guest's kernel numbers
  its cores 0..N-1 (its window). The dispatcher keeps the window
  (`w_cbase`, `w_ccount`): it restores it on every trap where the host's
  kernel sets 0, adds `corebase` to a window's base and to the node of every
  endpoint it mints for a core of the guest, and takes it off the node of an
  endpoint it reads (`svc SEND`). A guest's worker tells its core 0 when it runs
  the guest's code (until then the host's dispatcher on that core would drop
  what the guest's core 0 gives it).

Limits: it needs 6 cores for itself besides the host's 6, so a 12-core machine
(as `make boot`; not the RTL's 8); its core 0 is always
busy; the disk is a RAM disk of 3 MiB, lost when it stops, with the servers and
a few programs (no `vi`, compilers or sources); there is no Ctrl-C (the host's
Ctrl-C detaches the console), no framebuffer, network or sound in it; it runs
no guests of its own (`GSTART` is refused); without `-p` the image does not
even load (the host keeps 256 KiB for an image, 2 MiB with `-p`). A guest
StrataOS is as confined as any guest: everything it holds is in its arena, and
`guest stop` ends it. `tools/test-guest-os.sh` runs a session (the boot, a
listing, a pipeline, a file written and read back, `ps`, Ctrl-], `guest stop`,
the cores reused; then a second guest StrataOS halted from inside).

#### Visibility

A guest's cores show in `cores` (and `ps`) as a guest's: they carry the
`CF_GUEST` flag and run no StrataOS pid. `guest` with no arguments (or
`guest list`) lists the running guests — id, cores, arena size, state — through
`proc` op 42 / kernel `GINFO`.

### 2.14 Messages between machines (`swarm`)

A first cut of `doc/swarm-proposal.md` (its stages 1 and 3, data only):

- **Any program can be a server.** A program says so in its image: its
  code starts with a jump over three words, `"SYS2"`, then `"SERV"`
  (`j main`, `.word 0x32535953`, `.word 0x56524553`). proc reads that
  when fs has loaded the image and makes the program the server of an
  empty core, as `ws` is, so it may REGISTER a name that other programs
  LOOKUP: a name is 1..24 bytes, and the registry holds 16. SPAWN mode
  bit 2 (the shell's `-s`) does the same for a program that does not say
  so. `greetd &` serves "hello" (GREET a name, COUNT), `greetd NAME &`
  the same under NAME; `greet [-n NAME] WHO` calls it. (The proposal's
  sharing of a core by server index is later work: a user server takes a
  core of its own.)
- **`swarm`** (`os/servers/swarm.s`; `swarm &` in the LAN disks' rc; its
  image says it is a server). It keeps
  `net`'s endpoint in c3 (it offers no tty) and listens on TCP port 5640.
  A local program asks it to relay a request (CALL, `os/lib/swarmc.s`:
  machine, server (24 bytes), header, data); it sends that, as a frame, to the
  machine's swarm, which makes the request to its own server, as itself,
  and sends back the reply (header and data). A machine is a LAN name (a
  name without a dot is `NAME.lan`; names stay resolved for 60 s, and a
  failed call drops one). Memory lent with a request does not cross (−5);
  a machine that does not answer within 5 s gives −8 (never retried). One
  call goes out at a time; calls in are served meanwhile.
- **Exports.** `/etc/exports` says which servers a machine answers for
  others, a line each, `NAME` or `NAME ro` (fs read-only: READ, OPEN mode
  0, CLOSE, CWD, STAT, STATFS, QUERY, TAGS2, GETATTR, FIND); `swarm` for
  `on`. No file: nothing (−5). The LAN disks (`make lan`, `make wlan`, the
  play page's LAN) carry `fs ro`, `swarm`, `hello` and
  `greeter-of-the-whole-lan` (a name of 24 bytes, for `greetd
  greeter-of-the-whole-lan &`). The switch is the only
  gate (no secret yet).
- **Programs.** `at MACHINE CMD`: CMD runs here, but its c2 is swarm's
  (SPAWN mode bit 3) and `at` BINDs it to MACHINE, so its file operations go
  to MACHINE's fs: `at beta ls /etc`, `at beta cat /etc/exports` with the
  ordinary programs. A program only MACHINE has is read from its disk into
  `/.at-PID` here, run from there and deleted after. `on MACHINE CMD`:
  MACHINE's swarm runs CMD there, its standard input and output pipes
  there; `on` passes its own input on as it comes (`echo hi | on beta cat`,
  `on beta wc < FILE`; at its end CMD's input ends), prints what comes out
  and exits with what the shell would give CMD's status (130 killed). Ctrl-C
  is an interrupt for CMD there (SIGNAL: a program that catches it, such as
  `ping`, ends as it chooses); a second one kills it. `on -c MACHINE CMD`
  only starts CMD there (RUN mode bit 0): in a new window of its screen
  when ws runs there (`term CMD`), else with its output on its console and
  no input; `on` exits 0 once it started. Forth's `everywhere CMD` and
  `everywhere& CMD` (`lang/forth/lan.fs`, loaded on demand) do either on
  every other machine of the LAN, as the switch lists them (`everywhere
  ps`, `everywhere& nav`), and Stratalk's `Lan everywhere: 'ps'` (each
  machine's output, a Dictionary) and `Lan startEverywhere: 'nav'`
  (`lang/stratalk/kernel/Net.st`, with `Net`, `TcpSocket`, `UdpSocket` and
  `Machine`). `rcat MACHINE PATH`:
  OPEN, READ, CLOSE to MACHINE's fs spelled out. `greet @MACHINE [-n
  SERVER] NAME`: greetd on MACHINE.
- **Nothing left behind.** A far job belongs to the caller's machine: one
  nobody asks about for 15 s is killed (its `on` was killed, or its machine
  went), and a connection that closes takes its jobs and the fs handles its
  callers held with it. `at`'s UNBIND tells the far swarm (GONE) to close
  the handles its child left open there.
- **Trust.** A request is made on the far machine by its swarm: every
  remote caller is that swarm's pid there (fs handles, the children `on`
  starts). `make swarm-demo` shows it all in one window; the test `swarm`
  checks it on three machines (with input, a far-only program and the
  lease), `swarm-intr` Ctrl-C on two (consoles on pseudo-terminals).

## 3. Tests

- `make test` compares every example on the emulator and the RTL
  instruction by instruction (`tools/compare.sh`, `-T virtual`), and a
  scripted StrataOS session (`os/demo.txt`) on both
  (`tools/compare-boot.sh`: console output, normalised where it shows
  timing, the boot ROM's traces, and exit status 0). With timer-driven
  preemption the two machines' event orders differ (emulator rounds and
  RTL cycles are different time bases), so the OS run cannot be compared
  trace for trace.
- `tools/test-break.sh`: Ctrl-C kills a runaway program and the shell
  survives, on both machines. `tools/test-sh.sh`: a scripted interactive
  shell session with editing keys, compared with `tools/test-sh.out`.
  `tools/test-preempt.sh`: two `spin` processes on one core both make
  progress; `ps` shows context switches. `tools/test-isolate.sh`: nothing
  one process leaves in its core's D-LS or in its arena is visible to the
  next, and an image shorter than its headers say is refused (2.2). `tools/test-boot-jit.sh`: the
  demo session three times under the JIT's coarser interleaving.
  `tools/test-guest.sh`: guests (2.13): a benign one, a hostile one (its
  attacks refused, nothing of StrataOS's left on its cores), and the Forth
  guest's session with the console attached, Ctrl-], `guest attach`, `bye`
  and `guest stop`; `os/guest-demo.txt` is a guest session on the emulator
  and the RTL in lockstep (`tools/compare-boot.sh`).
- `tools/test-fb.sh`: frames written with `-F` are byte-identical on the
  emulator and the RTL. `tools/test-jit.sh`: the JIT against the
  interpreter. `conformance/run.sh`: the conformance suite on the
  interpreter, the JIT and the RTL (`net`: the network interface on the
  loopback link).
- `tools/test-net.sh`: TCP/IP. One machine with the test peer (`-N
  peer,nodns`, `-j -T virtual`): ping over loopback and to the peer, TCP
  through `tcpecho` (a 300 KB file compared with itself), UDP, a refused
  connection, `netstat`, DNS (names, a CNAME, two addresses, no such name,
  the second resolver when the first does not answer, none answering),
  compared with `tools/test-net.out`; two emulators linked over host UDP:
  ping, TCP both ways, UDP; and the NAT offline, against TCP and UDP echo
  servers on 127.0.0.1 (`tools/net-echo.py`): TCP both ways with a 300 KB
  file, UDP, RST, three inbound connections through `fwd=`.
  `tools/test-wasm.sh` also runs StrataOS in the WebAssembly build with
  the page's DNS over HTTPS (a stubbed fetch) and through `tools/netrelay`.
- `tools/test-net.sh`: TCP/IP. One machine with the test peer (`-N peer`,
  `-j -T virtual`): ping over loopback and to the peer, TCP through
  `tcpecho` (a 300 KB file compared with itself), UDP, a refused connection,
  `netstat`, compared with `tools/test-net.out`; then two emulators linked
  over host UDP: ping, TCP both ways, UDP.
- `tools/test-http.sh`: `httpd`. One machine (`-j -T virtual`) fetches
  pages over loopback with `echo REQUEST | nc 127.0.0.1 80`: the index, a
  listing and its facets, files by tag path, `%XX` and a query, HEAD, 301,
  400, 404, 405, `/~ps`, a 300 KB file (sizes against `wc` and the host),
  `/` without `index.html`, and browser-style requests (CR LF, a 3 KB
  Cookie header) from the test disk `build/http-test/disk.img`, compared
  with `tools/test-http.out`; then two emulators over host UDP: a quick
  request is answered while a slow connection waits.
- `tools/test-vi.sh`: the editor. A scripted session (`-j -T virtual`)
  edits files with inserts, motions, counts, operators, yank and put,
  undo, redo and `.`, searches, `:w NAME`, `:q!`, `:e`, options, a file
  bigger than the whole D-LS (`seq 15000`: 77 KiB) and the 333 KiB shell
  source; the files it wrote (`cat`, `wc`, `grep`), with vi's screens
  taken out, are compared with `tools/test-vi.out`, and the screens are
  checked for the SGR colours of an `.s` and an `.fs` file (a Forth `(`
  comment carried over a line). A second boot sends Ctrl-C (`-b`) while
  vi runs: it carries on. `tools/vi-shots.sh` (not run by `make test`)
  takes pictures of vi in the window server's terminal:
  `build/vi-shots/asm.png`, `forth.png` (`-f`: of `forth vi.fs`,
  `fs-asm.png`, `fs-forth.png`).
- `tools/test-vic.sh`: the editor's C, Stratalk and Prolog colours. A
  scripted session types a C file with every kind of token, ends a comment
  by an edit, enters `cc.c` in the middle of its first comment, opens a
  file whose comment runs over 100 lines (from inside, after an edit far
  above ends it, and scrolling back up into it), types a comment in insert
  mode while the screen scrolls, and tries `:syntax off` and a `.h` file;
  then it types a `.st` and a `.pl` file with every colour of each, and
  opens a `.st` file whose comment and then string run over 100 lines
  (each from inside, and after an edit that makes the string a comment)
  and a `.pl` file whose comment does. Each session's
  output is played into an 80 × 24 grid, and its last frame, with the
  colour of each run of cells, is compared with `tools/test-vic.out`; an
  SGR that changes nothing (the colour in effect, or another SGR before
  any non-blank byte) fails it. `tools/test-vic.sh -f` runs the same
  sessions with the Forth editor (`forth vi.fs`) and compares its frames
  with the same file.
- `tools/test-viv.sh`: visual mode. Copies of one file are edited with each
  kind of selection and each operator (undo, redo and `.` after them, `:`
  on `'<,'>` with `:d :y :w`, block `I A c`, `gv`, `o`, `'<`, a selection
  made with mouse reports typed on the console, the wheel); the frame at
  the end of each stretch of visual mode (reverse video and colours, the
  status line) and the files written are compared with
  `tools/test-viv.out`. `-f` runs the same keys with `forth vi.fs` against
  the same file.
- `tools/test-nav.sh`: the file navigator. A scripted console session
  (`-j -T virtual`) copies a file into the other panel, answers F8's
  question n and then y, tags a file with the other panel's tag (F2) and
  enters the subdirectory that makes, edits a file in `vi` through F4 (a line
  written with `:wq`), opens the help, searches for a file made deep in the tree,
  views it as text and in hex, and finds a snapshot read-only; the screens
  and the shell's listings afterwards are checked. `-w`: nav in a `term`
  under `ws`, driven by the mouse only (a click on a file, one on the
  bar's Delete), the disk written back and read with `stdb`.
- `tools/test-vifs.sh`: the Forth editor (`forth vi.fs`) with the keys of
  `tools/test-vi.sh`; the files it writes are compared with
  `tools/test-vifs.out` and with `tools/test-vi.out` (the assembly vi's:
  they must be the same files), then the highlighting, a Ctrl-C while it
  runs, and `vi FILE` at the Forth prompt after `include vi.fs`.
- `tools/test-fs-progs.sh`: the Forth ports of the programs (`forth
  seq.fs 20`, ...) against the assembly programs in one session: 36 cases
  must give the same bytes on the console, 10 status reports (ps, cores,
  uptime, ...) are compared with `tools/test-fs-progs.out`, numbers masked;
  then a Ctrl-C and the ports at the Forth prompt.
- `tools/test-as.sh` (run on its own, not by `make test`): the self-hosted
  assembler against `sasm`, including a StrataOS boot that assembles and
  runs a program.
- 
