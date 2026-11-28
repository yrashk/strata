# Many StrataOS machines on one network: survey and plan

Status: steps 1 to 4, 6 and 7 of the plan are built: the switch
(`tools/strata-switch.c`, test `lan-switch`), the simulators' `-N lan`
with `tools/lan.sh` (tests `lan`, `lan-rtl`), the NAT shared by several
machines (`-n`, test `lan-nat`), the play page's machines and LAN modes with
the switch in JavaScript (tests `lan-switch-js`, `wasm`'s `web-lan`), the
guest's part (`ifconfig`, `lan`, a number that follows the link) and the
documents. Step 5 (across the Internet) is postponed; its decisions (section
4) are open. Built besides, not in the plan: `make wlan` (below). The survey describes the tree at commit 6b5059d
(2026-11-27).

The goal: any number of StrataOS machines (the emulator, the RTL simulator,
the browser's WebAssembly build) on one network, on one computer or across
the Internet, and easy to set up on the desktop and on the play page.

## 1. What exists

**The device.** The network interface (`DEV_NET`, `common/net.h`) carries raw
IPv4 packets: no link layer, no MAC addresses, no ARP. STATUS bits 31..26
carry a host number the link suggests; bit 25 says the far end is a NAT.

**The guest.** The net server (`os/servers/net.s`) has no routing: every
address is on the link, so a packet goes out with its destination and the far
end decides. Its address, when `net` is started without one, is 10.0.2.15 on a
NAT link, 10.0.0.n if the link suggests n, else 10.0.0.1. It reads STATUS once,
at start. Resolvers: 8.8.8.8 and 1.1.1.1, or `/etc/resolv`.

**The far ends** (`-N`, in `common/net.h`, shared by `strata-emu` and
`strata-rtl`):

| mode | machines | what it is |
|---|---|---|
| `none`, `loop` | 1 | no link; a loopback plug |
| `peer[,nodns]` | 1 | a built-in peer: ping, UDP echo, `*.test` names, other names through the NAT |
| `nat[,fwd=H:G]` | 1 | the real network through `common/netnat.h` (guest 10.0.2.15) |
| `udp:L:HOST:R` | exactly 2 | a cable: one host UDP datagram per packet, a connected socket, one peer only |
| `web` (browser) | 1..63 tabs | `BroadcastChannel("strata-net")`: tabs of one browser, one origin; every packet to every tab; numbers agreed by a hello and a 300 ms wait |
| `web,nat` (browser) | 1 | a WebSocket to `tools/netrelay` (the NAT behind it); one page at a time |

**Tests.** `tools/test-net.sh` part 2 runs two emulators on a `udp:` cable
(ping, tcpecho, files both ways, UDP); `make test-wasm` runs the relay against
a local `netrelay`. The tab link was checked by hand.

**What is missing** for the goal:

1. More than two desktop machines: `udp:` is point to point.
2. A desktop machine and a browser machine together: the only thing a page
   can reach on the desktop is `netrelay`, and that is a NAT, not another
   machine.
3. Two browsers that are not tabs of one browser: nothing.
4. Several machines and the Internet together: the NAT serves one guest
   (`nat_guest` is "the guest's address, as last seen"; `fwd=` goes to it).
5. Names: a machine on a link is known only by its number.
6. Ease: every multi-machine setup today means hand-picked ports, hand-copied
   disks and one terminal per machine; on the page, one machine per tab.

## 2. Design

### 2.1 One idea: a switch

A **switch** is a process (or a piece of a page) that machines join. It
gives each member a host number (so the machine is 10.0.0.n with no change to
the OS), forwards each packet to the member whose address is its destination,
answers names, and optionally sends everything else to the NAT. Because the
guest has no routing, an IPv4-address switch is all a LAN needs: no ARP, no
MAC learning.

There are two implementations of it, with one protocol and one test of their
agreement:

- **`tools/strata-switch.c`** (C, no dependencies, grown from
  `tools/netrelay.c`, which it replaces): members over UDP (desktop
  simulators) and WebSocket (pages); optional NAT uplink (`netnat.h`).
- **`site/play/switch.js`** (JavaScript): the same switch for the play page
  (machines on one page, tabs of one browser) and for a hosted room server
  (section 2.6). No NAT: a page cannot open sockets.

### 2.2 The protocol

One message is one datagram (UDP) or one binary WebSocket message. Its first
byte tells what it is:

- `0x4_`: an IPv4 packet, as today (the existing relays already speak this).
- `0x00`: a control message: `00 'H' ver room name token` (hello),
  `00 'A' n name` (welcome: host number and the name actually given),
  `00 'M' n name ...` (the members, sent on every change; for the page's UI),
  `00 'K'` (keep-alive: UDP members every 15 s; silent for 60 s means gone),
  `00 'B'` (bye), `00 'E' text` (refused: room full, bad token, name taken).

Rules the switch enforces:

- **Addresses.** A member gets the lowest free number in 1..60, or the one it
  had: the switch keeps name → number for 10 minutes, so a machine that is
  restarted comes back at the same address. `ip=N` asks for a number.
- **No spoofing.** A packet whose source is not its member's address is
  dropped and counted (the guest can `SETIP`; it then stops being heard).
- **Forwarding.** Destination a member: to it. 10.0.0.255 or
  255.255.255.255: to all others. Anything else: to the NAT uplink if there is
  one; otherwise a TCP SYN is answered with a RST (a refused connection at
  once, not a 30 s timeout) and the rest is dropped.
- **Names.** A DNS query (UDP port 53, to any address) for `NAME.lan` is
  answered by the switch with the member's address; `switch.lan` and the
  member list need nothing in the guest. Any other name: to the NAT's DNS when
  there is an uplink, DNS over HTTPS in a page, otherwise an immediate
  "refused" (the guest's resolver does not sit through four timeouts).
- **Limits** (per member): queue and rate (packets and bytes a second), so one
  busy member does not starve the rest; a member's 16-packet receive queue in
  the device already drops on overflow, and TCP copes with that today.

### 2.3 The device side

`common/net.h` gets one mode, used by both simulators unchanged in the guest:

```
-N lan[:HOST[:PORT]][,name=NAME][,room=ROOM][,token=T][,ip=N]
```

Default `127.0.0.1:8766`, name = the host's short name plus a counter. At
open it sends the hello and waits up to 2 s for the welcome (before the
machine runs, so the guest's `net` sees the host number in STATUS on its first
read: no race). `net_host_poll` sends keep-alives and drops control messages.
`net_live` is true. If nothing answers at a loopback address, it starts
`build/strata-switch` itself (detached; the switch exits a minute after its
last member leaves). So `strata-emu -N lan ... ` in three terminals is a LAN
of three, with nothing else to run.

In the browser, `-N web` stays the module's mode; `site/play/net.js` speaks
the protocol, and the page does the hello before it starts the machine and
passes the number as an argument (`web_net_hint` before the first
instruction), which removes the 300 ms race of the tab link.

### 2.4 Several machines through one NAT

`netnat.h` becomes multi-guest: the guest address is kept per flow (UDP flows
already key on it; TCP connections and ICMP echo identifiers get it too),
replies go back to the flow's guest, and `fwd=HOSTPORT:GUEST:GUESTPORT` names
the member (`GUEST` a name or a number; `fwd=H:G` keeps meaning the only or
first member). 10.0.2.2 (the host) and 10.0.2.3 (DNS) keep their meaning on a
LAN with an uplink: no routing is needed for them either. `-N nat` itself
stays as it is, a one-machine LAN with an uplink, so `test-net` is untouched.

Default: the uplink is off, and it serves only members that joined over a
loopback address unless `--nat-remote` is given. A switch open to the
Internet is never, by default, a way out to the host's network.

### 2.5 Ease of use

**Desktop.**

- `strata-emu -N lan` (section 2.3): the LAN with no setup.
- `make lan N=3 [NAT=1] [WITH_RTL=1]` (`tools/lan.sh`): starts the switch, copies
  the disk for each machine into `build/lan/NAME.img` (kept between runs, so
  each machine keeps its files), names them `alpha`, `beta`, `gamma`, ...,
  and runs each in a tmux pane when tmux is there (else it prints the command
  lines for separate terminals). `WITH_RTL=1` makes one of them the RTL simulator.
  At each prompt: `ping beta.lan`, `nc gamma.lan 7`, `httpd &` and
  `nc alpha.lan 80`.
- `strata-switch` prints who joins and leaves, the members' addresses, and
  per member the packets in, out and dropped; `-l` lists the URL a page should
  use (`ws://127.0.0.1:8766`).

**The play page.**

- **"Add a machine"**: a second, third, ... machine in the same page, each in
  its own worker, shown as tabs over the screen (the name on each). They are
  on an in-page LAN (`switch.js` in the page, a `MessagePort` per worker) at
  once; nothing to choose. Names that are not `.lan` go to DNS over HTTPS as
  in today's peer mode.
- The Network menu becomes: *Internet names only* (today's peer + DNS over
  HTTPS, one machine), *This page's machines* (the default as soon as there
  are two), *My tabs* (today's tab link, now on `switch.js`: the tab holding
  the Web Lock `strata-switch` runs the switch, so packets go to one tab, not
  all; names work), *A switch* (a URL, `ws://127.0.0.1:8766` filled in: the
  desktop's switch, so desktop and browser machines are one LAN; or a remote
  `wss://` one).
- **Invite.** With *A switch* (or a hosted room, 2.6), an "Invite" button
  copies `…/play/?lan=URL&room=ROOM`; opening that link starts StrataOS on
  the LAN. The page always says where packets go before it connects (as the
  relay does today), and asks once before connecting to a URL that came from a
  link rather than from the user.
- A members strip: who is on the LAN (from the `M` messages), with each
  address; clicking one types `ping NAME.lan` at the prompt.

### 2.6 Across the Internet

Three ways, cheapest first:

1. **Two desktops, no server**: `-N udp:` already works; it becomes
   documented as such (and gains the `lan` hello so names work at both ends).
2. **A switch someone runs** on a reachable host:
   `strata-switch -a 0.0.0.0 --token T`. Desktops join over UDP (the member
   speaks first and keeps the NAT mapping open with keep-alives, so a desktop
   behind home NAT needs no port forwarding). Pages on the HTTPS site need
   `wss://`: a TLS proxy in front of the WebSocket port
   (`caddy reverse-proxy --from lan.example.org --to 127.0.0.1:8766`),
   written up in the README. UDP is not encrypted: the README says so.
3. **Hosted rooms** (needs a decision, below): `switch.js` in a Cloudflare
   Worker with one Durable Object per room (WebSocket hibernation: a quiet
   room costs nothing). The play page's "New LAN" creates a room with a
   128-bit random name and gives the invite link: two people in two browsers
   are on one LAN in two clicks. No NAT, ever: a room is only its members.
   Per-room limits (60 members, rate per member, idle rooms dropped).

Desktops reaching a `wss://` room (3), or a switch behind TLS (2), need a TLS
client, which the C tree does not have. Recommended: `strata-switch --trunk
wss://…` hands the trunk to a small Node helper (`tools/lan-trunk.mjs`,
Node ≥ 22 has `WebSocket`; Node is already needed for `test-wasm`). A trunk
is a switch-to-switch link: the local switch joins the room as one member
carrying several numbers, which the room assigns (the hello carries a count).
So a desktop LAN, a local browser and a remote room can all be one network.

Later, if relayed traffic costs too much: WebRTC data channels between pages,
with the room as the signalling server only.

### 2.7 The guest

Nothing in StrataOS has to change for 2.1–2.6: addresses come from the
existing STATUS bits, names from DNS, the Internet from the NAT's addresses.
Optional, in this order:

- `ifconfig` prints the link's kind (STATUS already has it) and, on a LAN,
  its name (`hostname`: one DNS query for `self.lan`, which the switch answers
  with the asker's own name and address).
- A `lan` program: the members, from a DNS TXT query for `members.lan`
  (the net server's RESOLVE gives A records only; this needs a small op or a
  raw UDP query from the program).
- The net server re-reads the host number when the link comes up after boot,
  so a page can move a running machine to another LAN without restarting it.

Limit kept: 60 machines per LAN (STATUS has 6 bits for the host number).
More would need an address register in the device: a platform change in every
place (emulator, RTL, debug engine, manual), not worth it now.

## 3. Plan

Each step ends with its tests passing (`make test-mid`, then the step's own
test) and lands on its own.

1. **The switch in C.** `tools/strata-switch.c` from `netrelay.c`: UDP and
   WebSocket members, the protocol of 2.2, addresses, no spoofing,
   forwarding, `.lan` names, refused SYNs, limits, the log. `netrelay` stays
   as a name for `strata-switch --nat` with one member, so the play page's
   relay mode keeps working. *Test `lan-switch`* (fast): a scripted client in
   C drives the switch with packets and control messages and compares what
   comes back with an expected file.
   *Done (2026-11-27):* the switch as described, without the NAT uplink
   (that is step 3, so `netrelay` stays its own program until then; it now
   shares the handshake's SHA-1 with the switch, `common/wskey.h`). The
   scripted members are `tools/test-lan-switch.py`, in Python rather than C,
   so that step 4 can point the same script at `switch.js`.
2. **`-N lan` in `common/net.h`**, the auto-started switch, `tools/lan.sh`,
   `make lan`. *Test `lan`* (mid): a switch and three emulators (JIT, real
   time): numbers 1..3, `ping beta.lan`, tcpecho across, a file each way, UDP,
   a machine restarted gets its address back, `SETIP` to another's address
   is not heard, a connection to an absent address is refused at once.
   *Test `lan-rtl`* (full): an emulator and the RTL simulator on one LAN.
   *Done (2026-11-27)*, with these differences: a machine with no `name=`
   is named by the switch (`m3`), not after the host; `ip=N` and `nostart`
   are options too, and `lan.sh` gives alpha, beta, ... the numbers 1, 2, ...
   so they do not depend on who starts first. The started switch logs to
   `$TMPDIR/strata-switch-PORT.log`. The test checks a machine taking its
   number back and a refused connection; the spoofing check stays in
   `lan-switch` (StrataOS has no command that changes its address). The RTL
   machine runs with `-T virtual` (in real time its timer swamps it), and
   its script has no `sleep` (a virtual second is about 100 real ones).
3. **Multi-guest NAT** in `netnat.h` and the uplink in the switch.
   *Test `lan-nat`* (mid): two guests at once through the uplink to
   `tools/net-echo.py`, DNS through it, `fwd=` to a named guest; `test-net`
   part 3 unchanged.
   *Done (2026-11-28):* `strata-switch -n [-R] [-f HOSTPORT:GUEST:GUESTPORT]`.
   `netnat.h` already kept the guest's address with every flow; what changed
   is that each ping leaves with a sequence number of the NAT's own (two
   guests pinging one host no longer mix), a forward can name its guest
   (`nat_fwd_to`), and the tables can be made larger by the embedder. The
   uplink serves only the default room (two rooms can both have a
   10.0.0.1, which the NAT could not tell apart), and 10.0.0.0/24 never goes
   out. Not tested: DNS through the uplink and pings to the Internet (the
   tests run offline); members on other computers (`-R`). `netrelay` stays
   its own program: the play page's relay mode sends packets without a
   hello, and step 4 changes that page anyway.
4. **`switch.js` and the page.** The switch in JS; *test `lan-switch-js`*
   runs step 1's script against it under Node and requires the same output
   (the two implementations agree). Then the page: "Add a machine", the
   Network menu of 2.5, the tab link on Web Locks, *A switch* with the
   desktop's switch prefilled, Invite, the members strip. *`test-wasm`* gains:
   two wasm machines and a native emulator on one `strata-switch`, ping and
   TCP between all three. Checked in the in-app browser: two machines on one
   page, two tabs, page plus desktop.
   *Done (2026-11-28):* `site/play/switch.js` (no NAT; a DNS hook the page
   answers over HTTPS), `tools/switch-node.mjs` (it served on UDP and
   WebSocket with the C switch's flags), `StrataNet.join` in `net.js`,
   `site/play/lan.js` (the three LAN modes), and the page: a worker and a
   record per machine (console history, an off-screen screen, status), tabs
   over the screen, "+ Add a machine" (from a one-machine network it moves to
   *this page's machines* and restarts), the members strip (a click types a
   ping), Invite (and a page opened from one asks before connecting); on a
   LAN the presets boot `disk-lan.img` / `disk-wlan.img`. The old tab link
   (every packet to every tab) is gone. `web-lan` pings by name among a native
   emulator and two WebAssembly machines on the JavaScript switch (ping only,
   not TCP). Checked in the in-app browser: two machines on one page, both
   with StrataOS and with the window server; two tabs, and the tab that ran
   the switch closed (the other took over, its machine joined again); the
   page's machine on the desktop's C switch beside a desktop emulator; an
   invitation link.
5. **Across the Internet.** The trunk and `tools/lan-trunk.mjs`; tokens;
   `--nat-remote`; the README's self-hosting section (TLS proxy). Then, if
   wanted, the hosted rooms (`site/lanroom/`, a Worker and its Durable
   Object, deployed separately from Pages) and "New LAN" on the page.
   *Test `lan-trunk`* (mid): two switches trunked over loopback, a machine on
   each.
6. **The guest** (2.7), each item with its line in `test-lan`.
   *Done (2026-11-28):* the switches answer a UDP datagram to 10.0.0.62 port
   8766 (`self`: the asker's name and address; anything else: the room's
   members), which is simpler than DNS TXT records; `lan [self]` prints it,
   `ifconfig` adds `lan  NAME.lan 10.0.0.N` when the link gave a host number;
   the net server follows the link's number (`link_check`: at most once a
   second, only when it wakes anyway, so no timer of its own; not on a NAT
   link nor after `ifconfig ADDRESS`), and the desktop's `-N lan` takes a new
   number from a second welcome. `self.lan` stays an A record (no CNAME).
7. **Documents.** `common/net.h`'s header, `web/README.md` "Networking",
   `doc/strataos.md` (the net server's addresses), the play page's about
   text, `ROADMAP.md`, `HANDOFF.md`; a manual paragraph on the link modes.
   *Done (2026-11-28)*, the manual in `ch-toolchain.tex` (`-N lan`) and
   `ch-os.tex` (the programs, the address that follows the link).

Touched: `common/net.h`, `common/netnat.h`, `tools/` (switch, lan.sh,
lan-trunk.mjs, tests), `tools/tests.sh` (one line per test, each with its own
port range), the `Makefile` (`strata-switch`, `lan`), `site/play/`
(`switch.js`, `net.js`, `play.js`, `worker.js`, `index.html`). Not touched
unless step 6: `os/`. Not touched: the RTL, the ISA, `platform.h`.

### Several machines in one window (added 2026-11-28)

Not in the plan above; asked for along the way and built:
`tools/strata-wlan.c`, `make wlan`. The machines stay processes of their own
(the emulator keeps one machine in globals; the RTL is one Verilator model;
an emulator and an RTL machine can then share the view, and one crash does
not take the others). The simulators got a display mode, `-g shm:PATH`: the
framebuffer copied into a shared file and input taken from a ring in it
(`common/wlan.h`). The viewer starts the switch and the machines and is
their window: tiled or one window each, zoom Fit or a percentage, focus,
maximise. The browser's counterpart is step 4's "Add a machine".

## 4. Decisions to make

1. **Hosted rooms** (2.6, 3): run a public room service (Cloudflare Worker,
   an account and a small monthly risk of cost and abuse), or self-hosting
   only. Without it, two browsers in different places need someone to run a
   switch behind TLS.
2. **TLS for desktops**: the Node helper (recommended), linking a TLS
   library into `strata-switch` (against the tree's no-dependency rule), or
   desktops reach remote switches over UDP only.
3. **The default on the play page** with one machine: stay *Internet names
   only* (today), or join a LAN of this page's machines from the start.
4. **Machine names**: Greek letters by default, or the user types one.
