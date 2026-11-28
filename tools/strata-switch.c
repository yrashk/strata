/* strata-switch: a network of Strata machines (doc/lan-proposal.md). Machines
 * join it, each gets a host number n and is then 10.0.0.n, and the switch
 * passes each packet to the member whose address is its destination. The
 * device carries raw IPv4 and StrataOS routes nothing (every address is on
 * the link), so a switch by IPv4 address is all a LAN needs.
 *
 *   strata-switch [-a ADDRESS] [-p PORT] [-t TOKEN] [-i IDLE] [-k KEEP]
 *                 [-x EXIT] [-r PACKETS] [-b BYTES] [-q]
 *                 [-n [-R] [-f HOSTPORT:GUEST:GUESTPORT]...]
 *
 *   -a, -p  where it listens: UDP (the simulators) and TCP for WebSocket
 *           (pages), both on ADDRESS:PORT (default 127.0.0.1:8766)
 *   -t      a token every hello must carry (default: none needed)
 *   -i      seconds after which a silent UDP member is gone (default 60)
 *   -k      seconds a departed member's name keeps its number (default 600)
 *   -x      exit this many seconds after the last member left (default 0:
 *           never)
 *   -r, -b  per member, packets and bytes a second it may send (default
 *           20000 and 50000000); what is over is dropped and counted
 *   -q      no log of members joining and leaving
 *   -n      the NAT uplink (common/netnat.h): what members send to addresses
 *           outside the LAN leaves through this host's sockets, as with the
 *           simulators' -N nat (10.0.2.2 is this host, 10.0.2.3 DNS, other
 *           addresses the real ones). Only for members of the default room
 *           (rooms may repeat addresses) that joined from this computer
 *   -R      the uplink for members on other computers too: they then reach
 *           whatever this host reaches. Think before giving it.
 *   -f      (with -n) connections to 127.0.0.1:HOSTPORT go to GUESTPORT of
 *           the member GUEST (a name, or a number), whoever has it then
 *   SIGUSR1 prints the members and their counters.
 *
 * Messages: one UDP datagram or one binary WebSocket message each. An IPv4
 * packet (first byte 0x4_), or a control message (first byte 0):
 *   00 'H' 1 WANT ROOM NAME TOKEN   hello (WANT: a host number, 0 any; each of
 *                                  ROOM, NAME, TOKEN a length byte and bytes)
 *   00 'A' 1 N NAME                  welcome: the host number and the name
 *   00 'M' COUNT (N NAME)...         the room's members, after every change
 *   00 'K'                           keep-alive (answered with one)
 *   00 'B'                           bye
 *   00 'E' TEXT                      refused (bad token, room full, version)
 * Members are in rooms (the empty name is a room too); each room has its own
 * numbers 1..60 and sees only its own packets. A hello for a name and number
 * that a member holds, from the same computer, is that machine started again:
 * the old member is dropped and the newcomer gets both.
 *
 * What it does with a member's packet:
 *   - its source must be the member's address, else it is dropped (spoofed);
 *   - to another member: passed on; to 10.0.0.255 or 255.255.255.255: to
 *     every other member of the room;
 *   - a DNS query (UDP port 53) to an address that is not a member: answered
 *     here: NAME.lan or NAME, a member's name -> its address; self -> the
 *     asker; switch -> 10.0.0.62; another NAME.lan: no such name; any other
 *     name: refused (no uplink yet), at once;
 *   - 10.0.0.62, the switch itself, answers pings, and a UDP datagram to its
 *     port 8766: "self" -> "NAME.lan 10.0.0.N\n" (the asker's own), anything
 *     else ("members") -> a line "10.0.0.N NAME.lan" for each member of the
 *     asker's room, the asker's own marked " (this machine)" (ifconfig, lan);
 *   - with the uplink (-n): anything else outside 10.0.0.0/24, and DNS
 *     queries for names that are not the LAN's, go out through the NAT;
 *   - a TCP SYN to an address nobody has is answered with a RST (refused at
 *     once, not after the guest's timeouts); anything else is dropped.
 *     10.0.0.0/24 is the LAN's own: it never goes out.
 * No dependencies: `make build/strata-switch` (part of `make all`). */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>

#define NAT_TCP 64              /* (the NAT's tables: for many guests) */
#define NAT_UDP 128
#define NAT_PING 64
#include "../common/netnat.h"
#include "../common/wskey.h"

#define SW_MEMBERS 256          /* members in all rooms */
#define SW_HOSTS 60             /* numbers 1..60 in a room */
#define SW_SELF 62              /* the switch: 10.0.0.62 */
#define SW_NET 0x0a000000u      /* 10.0.0.0 */
#define SW_MTU 1500u
#define SW_MSG 4096u            /* the largest message taken */
#define SW_OBUF (256u << 10)    /* a WebSocket member's output, at most */
#define SW_NAME 32
#define SW_ROOM 64

enum { M_UDP = 1, M_WS };
typedef struct {
  int kind;                     /* 0: free */
  bool joined, open;            /* hello done; (WebSocket) handshake done */
  struct sockaddr_in ua;        /* UDP: where it speaks from */
  int fd;                       /* WebSocket: its connection */
  uint8_t ib[SW_MSG + 16];      /* WebSocket: bytes received, not yet a frame */
  size_t il;
  uint8_t *ob;                  /* WebSocket: bytes not yet sent */
  size_t ol;
  char room[SW_ROOM + 1], name[SW_NAME + 1];
  int n;                        /* host number */
  uint64_t seen;                /* ms: last message */
  double tp, tb;                /* rate: packets and bytes it may still send */
  uint64_t tms;
  uint64_t in, out, drop, spoof, up;
  bool local;                   /* it joined from this computer */
} Member;
static Member mem[SW_MEMBERS];

typedef struct { bool on; char room[SW_ROOM + 1], name[SW_NAME + 1]; int n; uint64_t until; } Kept;
static Kept kept[SW_MEMBERS];

static int udpfd = -1, lsfd = -1;
static const char *token;
static unsigned idle_s = 60, keep_s = 600, exit_s = 0;
static double rate_p = 20000, rate_b = 50e6;
static bool quiet;
static volatile sig_atomic_t dump;
static bool uplink, uplink_remote;
typedef struct { unsigned hport, gport; char guest[SW_NAME + 1]; } Fwd;
static Fwd fwds[8];
static int nfwds;

static uint64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t sum(const uint8_t *p, unsigned n, uint32_t s) {
  for (unsigned i = 0; i + 1 < n; i += 2) s += (uint32_t)p[i] << 8 | p[i + 1];
  if (n & 1) s += (uint32_t)p[n - 1] << 8;
  return s;
}
static uint16_t fold(uint32_t s) {
  while (s >> 16) s = (s & 0xffff) + (s >> 16);
  return (uint16_t)~s;
}
static uint32_t addr_of(int n) { return SW_NET | (uint32_t)n; }
static const char *who(const Member *m) {
  static char b[160];
  if (m->room[0]) snprintf(b, sizeof b, "%s (10.0.0.%d, room %s)", m->name, m->n, m->room);
  else snprintf(b, sizeof b, "%s (10.0.0.%d)", m->name, m->n);
  return b;
}

/* ------------------------------------------------------------ sending */
static void ws_flush(Member *m) {
  while (m->ol) {
    ssize_t w = send(m->fd, m->ob, m->ol, 0);
    if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
    if (w <= 0) { m->ol = 0; return; }                 /* (the reader sees it close) */
    memmove(m->ob, m->ob + w, m->ol - (size_t)w);
    m->ol -= (size_t)w;
  }
}
/* One message to a member; false if it had to be dropped. */
static bool send_to(Member *m, const uint8_t *p, unsigned n) {
  if (m->kind == M_UDP) {
    return sendto(udpfd, p, n, 0, (struct sockaddr *)&m->ua, sizeof m->ua) == (ssize_t)n;
  }
  if (!m->open) return false;
  unsigned hl = n < 126 ? 2 : 4;
  if (m->ol + hl + n > SW_OBUF) return false;           /* it is not reading: drop, never wait */
  if (!m->ob) m->ob = malloc(SW_OBUF);
  uint8_t *f = m->ob + m->ol;
  f[0] = 0x82;                                          /* FIN, binary */
  if (n < 126) f[1] = (uint8_t)n;
  else { f[1] = 126; put16(f + 2, n); }
  memcpy(f + hl, p, n);
  m->ol += hl + n;
  ws_flush(m);
  return true;
}
static void send_text(Member *m, char kind, const char *s) {
  uint8_t b[256];
  size_t n = strlen(s);
  if (n > 250) n = 250;
  b[0] = 0; b[1] = (uint8_t)kind;
  memcpy(b + 2, s, n);
  send_to(m, b, (unsigned)n + 2);
}
static void deliver(Member *to, const uint8_t *p, unsigned n) {
  if (send_to(to, p, n)) to->out++;
  else to->drop++;
}

/* ------------------------------------------------------------ members */
static Member *member_at(const char *room, int n) {
  for (int i = 0; i < SW_MEMBERS; i++)
    if (mem[i].kind && mem[i].joined && mem[i].n == n && !strcmp(mem[i].room, room)) return &mem[i];
  return NULL;
}
static Member *member_named(const char *room, const char *name) {
  for (int i = 0; i < SW_MEMBERS; i++)
    if (mem[i].kind && mem[i].joined && !strcmp(mem[i].name, name) && !strcmp(mem[i].room, room)) return &mem[i];
  return NULL;
}
static Kept *kept_named(const char *room, const char *name) {
  for (int i = 0; i < SW_MEMBERS; i++)
    if (kept[i].on && !strcmp(kept[i].name, name) && !strcmp(kept[i].room, room)) return &kept[i];
  return NULL;
}
static bool kept_number(const char *room, int n) {
  for (int i = 0; i < SW_MEMBERS; i++)
    if (kept[i].on && kept[i].n == n && !strcmp(kept[i].room, room)) return true;
  return false;
}
static int members(void) {
  int c = 0;
  for (int i = 0; i < SW_MEMBERS; i++) c += mem[i].kind && mem[i].joined;
  return c;
}

/* The room's members, to each of them. */
static void announce(const char *room) {
  uint8_t b[3 + SW_HOSTS * (2 + SW_NAME)];
  unsigned o = 3, c = 0;
  for (int n = 1; n <= SW_HOSTS; n++) {
    Member *m = member_at(room, n);
    if (!m) continue;
    size_t l = strlen(m->name);
    b[o++] = (uint8_t)n; b[o++] = (uint8_t)l;
    memcpy(b + o, m->name, l);
    o += (unsigned)l;
    c++;
  }
  b[0] = 0; b[1] = 'M'; b[2] = (uint8_t)c;
  for (int i = 0; i < SW_MEMBERS; i++)
    if (mem[i].kind && mem[i].joined && !strcmp(mem[i].room, room)) send_to(&mem[i], b, o);
}

static void counters(const Member *m, const char *what) {
  fprintf(stderr, "strata-switch: %s %s: %llu in, %llu out, %llu dropped, %llu spoofed, %llu through the uplink\n", who(m), what,
          (unsigned long long)m->in, (unsigned long long)m->out, (unsigned long long)m->drop, (unsigned long long)m->spoof,
          (unsigned long long)m->up);
}

static void leave(Member *m, const char *why) {
  bool was = m->joined;
  char room[SW_ROOM + 1];
  strcpy(room, m->room);
  if (was) {
    if (!quiet) counters(m, why);
    Kept *k = kept_named(m->room, m->name);
    if (!k) for (int i = 0; i < SW_MEMBERS && !k; i++) if (!kept[i].on) k = &kept[i];
    if (k) {
      k->on = true;
      strcpy(k->room, m->room);
      strcpy(k->name, m->name);
      k->n = m->n;
      k->until = now_ms() + (uint64_t)keep_s * 1000u;
    }
  }
  if (m->kind == M_WS) close(m->fd);
  free(m->ob);
  memset(m, 0, sizeof *m);
  m->fd = -1;
  if (was) announce(room);
}

/* Lower case, letters, digits and '-' only, at most SW_NAME; out has room. */
static void clean(const uint8_t *s, unsigned l, char *out, unsigned max) {
  unsigned k = 0;
  for (unsigned i = 0; i < l && k < max; i++) {
    char c = (char)s[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') out[k++] = c;
  }
  out[k] = 0;
}
static bool name_taken(const char *room, const char *name, const Member *me) {
  if (!strcmp(name, "self") || !strcmp(name, "switch") || !strcmp(name, "lan")) return true;
  Member *o = member_named(room, name);
  return o && o != me;
}

static void hello(Member *m, const uint8_t *d, unsigned n) {
  if (m->joined) {                                       /* again: the welcome was lost */
    uint8_t b[4 + SW_NAME];
    size_t l = strlen(m->name);
    b[0] = 0; b[1] = 'A'; b[2] = 1; b[3] = (uint8_t)m->n; b[4] = (uint8_t)l;
    memcpy(b + 5, m->name, l);
    send_to(m, b, 5 + (unsigned)l);
    return;
  }
  if (n < 4 || d[2] != 1) { send_text(m, 'E', "this switch speaks version 1"); leave(m, "refused"); return; }
  unsigned want = d[3], o = 4;
  const uint8_t *f[3];
  unsigned fl[3];
  for (int i = 0; i < 3; i++) {
    if (o >= n || o + 1 + d[o] > n) { send_text(m, 'E', "a malformed hello"); leave(m, "refused"); return; }
    fl[i] = d[o];
    f[i] = d + o + 1;
    o += 1 + d[o];
  }
  if (token && (fl[2] != strlen(token) || memcmp(f[2], token, fl[2]))) {
    send_text(m, 'E', "a wrong token");
    leave(m, "refused");
    return;
  }
  clean(f[0], fl[0], m->room, SW_ROOM);
  char name[SW_NAME + 1];
  clean(f[1], fl[1], name, SW_NAME);
  int count = 0;
  for (int i = 0; i < SW_MEMBERS; i++) count += mem[i].kind && mem[i].joined && !strcmp(mem[i].room, m->room);
  if (count >= SW_HOSTS) { send_text(m, 'E', "the room is full"); leave(m, "refused"); return; }
  /* the same machine started again (its old process did not say bye: killed,
   * crashed): a hello from this computer for the name and the number a member
   * from this computer holds. That member is gone: the newcomer takes its place. */
  if (name[0] && want) {
    Member *o = member_named(m->room, name);
    bool same = o && o != m && o->n == (int)want &&
                ((o->kind == M_UDP && m->kind == M_UDP && o->ua.sin_addr.s_addr == m->ua.sin_addr.s_addr) || (o->local && m->local));
    if (same) leave(o, "was replaced (the machine started again)");
  }
  /* the name: as asked, or with -2, -3, ... when another member has it */
  if (name[0] && name_taken(m->room, name, m)) {
    char base[SW_NAME + 1];
    strcpy(base, name);
    for (int k = 2;; k++) {
      char suf[8];
      snprintf(suf, sizeof suf, "-%d", k);
      size_t bl = strlen(base), sl = strlen(suf);
      if (bl + sl > SW_NAME) bl = SW_NAME - sl;
      snprintf(name, sizeof name, "%.*s%s", (int)bl, base, suf);
      if (!name_taken(m->room, name, m)) break;
    }
  }
  /* the number: as asked if free, else the one this name had, else the lowest
   * free one that no departed member still keeps (else the lowest free one) */
  int num = 0;
  if (want >= 1 && want <= SW_HOSTS && !member_at(m->room, (int)want)) num = (int)want;
  Kept *k = name[0] ? kept_named(m->room, name) : NULL;
  if (!num && k && !member_at(m->room, k->n)) num = k->n;
  for (int pass = 0; pass < 2 && !num; pass++)
    for (int i = 1; i <= SW_HOSTS && !num; i++)
      if (!member_at(m->room, i) && (pass || !kept_number(m->room, i))) num = i;
  if (!num) { send_text(m, 'E', "the room is full"); leave(m, "refused"); return; }
  if (k) k->on = false;
  for (int i = 0; i < SW_MEMBERS; i++)                  /* nobody else keeps this number now */
    if (kept[i].on && kept[i].n == num && !strcmp(kept[i].room, m->room)) kept[i].on = false;
  if (!name[0]) {
    snprintf(name, sizeof name, "m%d", num);
    for (int j = 2; name_taken(m->room, name, m); j++) snprintf(name, sizeof name, "m%d-%d", num, j);
  }
  strcpy(m->name, name);
  m->n = num;
  m->joined = true;
  m->tp = rate_p; m->tb = rate_b; m->tms = now_ms();
  if (!quiet) {
    char from[64];
    if (m->kind == M_UDP) snprintf(from, sizeof from, "udp %s:%u", inet_ntoa(m->ua.sin_addr), ntohs(m->ua.sin_port));
    else snprintf(from, sizeof from, "a WebSocket");
    fprintf(stderr, "strata-switch: %s joined over %s\n", who(m), from);
  }
  hello(m, d, n);                                        /* joined: this sends the welcome */
  announce(m->room);
}

/* ------------------------------------------------------------ the uplink */
static bool uplink_for(const Member *m) { return uplink && !m->room[0] && (m->local || uplink_remote); }
/* The NAT's packets: to the member of the default room that has the address. */
static void nat_to_member(const uint8_t *p, unsigned n) {
  if (n < 20) return;
  uint32_t dst = be32(p + 16);
  if ((dst & 0xffffff00u) != SW_NET) return;
  Member *m = member_at("", (int)(dst & 255));
  if (m && uplink_for(m)) deliver(m, p, n);
}
static int nat_room_any(void) { return 16; }   /* (members' queues are theirs: TCP copes with drops) */
/* A forward's guest, now: its address, or 0 (nobody has it, or no uplink for it). */
static uint32_t fwd_guest(unsigned hport) {
  for (int i = 0; i < nfwds; i++) {
    if (fwds[i].hport != hport) continue;
    const char *g = fwds[i].guest;
    Member *m = g[0] >= '0' && g[0] <= '9' ? member_at("", atoi(g)) : member_named("", g);
    return m && uplink_for(m) ? addr_of(m->n) : 0;
  }
  return 0;
}

/* ------------------------------------------------------------ the switch's own answers */
/* An IPv4 header from src to dst with protocol pr, total length t, into r. */
static void ip_head(uint8_t *r, uint32_t src, uint32_t dst, uint8_t pr, unsigned t) {
  r[0] = 0x45; r[1] = 0; put16(r + 2, t); r[4] = r[5] = 0; r[6] = 0x40; r[7] = 0;
  r[8] = 64; r[9] = pr; r[10] = r[11] = 0;
  put32(r + 12, src); put32(r + 16, dst);
  put16(r + 10, fold(sum(r, 20, 0)));
}

/* The answer to a TCP segment (a SYN) to an address nobody has: a RST. */
static void refuse(Member *m, const uint8_t *p, unsigned hl, unsigned tl) {
  const uint8_t *t = p + hl;
  if (tl < hl + 20 || !(t[13] & 0x02) || (t[13] & 0x14)) return; /* SYN only (not ACK, not RST) */
  uint8_t r[40];
  memset(r, 0, sizeof r);
  uint8_t *s = r + 20;
  unsigned dl = tl - hl - (unsigned)(t[12] >> 4) * 4u;
  put16(s, be16(t + 2)); put16(s + 2, be16(t));        /* ports swapped */
  put32(s + 8, be32(t + 4) + 1 + dl);                   /* ACK their SYN */
  s[12] = 5 << 4; s[13] = 0x14;                         /* RST, ACK */
  ip_head(r, be32(p + 16), be32(p + 12), 6, 40);
  uint32_t ps = sum(r + 12, 8, 0) + 6 + 20;
  put16(s + 16, fold(sum(s, 20, ps)));
  deliver(m, r, 40);
}

/* A ping to the switch itself. */
static void echo(Member *m, const uint8_t *p, unsigned hl, unsigned tl) {
  if (p[9] != 1 || tl < hl + 8 || p[hl] != 8 || tl > SW_MTU) return;
  uint8_t r[SW_MTU];
  memcpy(r + 20, p + hl, tl - hl);
  unsigned t = 20 + tl - hl;
  r[20] = 0; r[22] = r[23] = 0;
  put16(r + 22, fold(sum(r + 20, t - 20, 0)));
  ip_head(r, be32(p + 16), be32(p + 12), 1, t);
  deliver(m, r, t);
}

/* A DNS query (UDP datagram at p + hl) to an address that is not a member:
 * answered here, or false when it is for the uplink to take. */
static bool dns(Member *m, const uint8_t *p, unsigned hl, unsigned tl) {
  const uint8_t *u = p + hl, *q = u + 8;
  unsigned ul = be16(u + 4);
  if (ul < 8 || hl + ul > tl) return true;
  unsigned n = ul - 8;
  if (n < 17 || (q[2] & 0x80)) return true;             /* a query, with a question */
  char name[256];
  unsigned o = 12, k = 0;
  while (o < n && q[o]) {
    unsigned l = q[o++];
    if (l > 63 || o + l > n || k + l + 2 >= sizeof name) return true;
    if (k) name[k++] = '.';
    for (unsigned i = 0; i < l; i++) { char c = (char)q[o++]; name[k++] = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
  }
  name[k] = 0;
  if (o + 5 > n) return true;
  unsigned qend = o + 5, qtype = be16(q + o + 1);
  bool lan = k >= 4 && !strcmp(name + k - 4, ".lan");
  if (lan) name[k - 4] = 0;
  uint32_t a = 0;
  int rcode;
  if (!strchr(name, '.')) {
    if (!strcmp(name, "self")) a = addr_of(m->n);
    else if (!strcmp(name, "switch")) a = addr_of(SW_SELF);
    else { Member *t = member_named(m->room, name); if (t) a = addr_of(t->n); }
  }
  rcode = a ? 0 : lan ? 3 : 5;                          /* found; no such name; refused (no uplink) */
  if (rcode == 5 && uplink_for(m) && (be32(p + 16) & 0xffffff00u) != SW_NET) return false; /* a real name: out */
  uint8_t r[SW_MTU];
  uint8_t *ru = r + 20, *rq = ru + 8;
  if (qend > SW_MTU - 28 - 16) return true;
  memcpy(rq, q, qend);
  rq[2] = (uint8_t)(0x80 | 0x04 | (q[2] & 1));          /* a response, authoritative, RD as asked */
  rq[3] = (uint8_t)(0x80 | rcode);                      /* RA */
  put16(rq + 4, 1); put16(rq + 6, 0); put16(rq + 8, 0); put16(rq + 10, 0);
  unsigned w = qend;
  if (a && (qtype == 1 || qtype == 255)) {
    rq[w] = 0xc0; rq[w + 1] = 12;                       /* the question's name */
    put16(rq + w + 2, 1); put16(rq + w + 4, 1);         /* A, IN */
    put32(rq + w + 6, 10);                              /* TTL: members come and go */
    put16(rq + w + 10, 4); put32(rq + w + 12, a);
    w += 16;
    put16(rq + 6, 1);
  }
  put16(ru, be16(u + 2)); put16(ru + 2, be16(u));       /* ports swapped */
  put16(ru + 4, w + 8); put16(ru + 6, 0);               /* (no UDP checksum) */
  ip_head(r, be32(p + 16), be32(p + 12), 17, 28 + w);   /* from the address that was asked */
  deliver(m, r, 28 + w);
  return true;
}

/* A UDP datagram to the switch's port: who the asker is, or the room. */
#define SW_INFO_PORT 8766
static void info(Member *m, const uint8_t *p, unsigned hl, unsigned tl) {
  const uint8_t *u = p + hl;
  unsigned ul = be16(u + 4);
  if (ul < 8 || hl + ul > tl) return;
  bool self = ul - 8 >= 4 && !memcmp(u + 8, "self", 4);
  uint8_t r[SW_MTU];
  char *d = (char *)r + 28;
  size_t room = SW_MTU - 28, k = 0;
  if (self) k = (size_t)snprintf(d, room, "%s.lan 10.0.0.%d\n", m->name, m->n);
  else
    for (int n = 1; n <= SW_HOSTS && k + 64 < room; n++) {
      Member *o = member_at(m->room, n);
      if (o) k += (size_t)snprintf(d + k, room - k, "10.0.0.%d %s.lan%s\n", n, o->name, o == m ? " (this machine)" : "");
    }
  put16(r + 20, SW_INFO_PORT); put16(r + 22, be16(u));
  put16(r + 24, (uint32_t)k + 8); put16(r + 26, 0);
  ip_head(r, addr_of(SW_SELF), be32(p + 12), 17, 28 + (unsigned)k);
  deliver(m, r, 28 + (unsigned)k);
}

/* ------------------------------------------------------------ a member's packet */
static void packet(Member *m, const uint8_t *p, unsigned n) {
  uint64_t t = now_ms();
  double dt = (double)(t - m->tms) / 1000.0;
  m->tms = t;
  m->tp += dt * rate_p; if (m->tp > rate_p) m->tp = rate_p;
  m->tb += dt * rate_b; if (m->tb > rate_b) m->tb = rate_b;
  if (m->tp < 1 || m->tb < n) { m->drop++; return; }    /* over its rate */
  m->tp -= 1; m->tb -= n;
  if (n < 20 || (p[0] >> 4) != 4) { m->drop++; return; }
  unsigned hl = (p[0] & 15) * 4u, tl = be16(p + 2);
  if (hl < 20 || tl < hl || tl > n) { m->drop++; return; }
  uint32_t src = be32(p + 12), dst = be32(p + 16);
  if (src != addr_of(m->n)) { m->spoof++; return; }
  m->in++;
  if ((dst & 0xffffff00u) == SW_NET && (dst & 255) >= 1 && (dst & 255) <= SW_HOSTS) {
    Member *to = member_at(m->room, (int)(dst & 255));
    if (to == m) return;                                /* (the guest keeps its own traffic) */
    if (to) { deliver(to, p, tl); return; }
  }
  if (dst == (SW_NET | 255) || dst == 0xffffffffu) {
    for (int i = 0; i < SW_MEMBERS; i++)
      if (&mem[i] != m && mem[i].kind && mem[i].joined && !strcmp(mem[i].room, m->room)) deliver(&mem[i], p, tl);
    return;
  }
  if (dst == addr_of(SW_SELF)) {
    if (p[9] == 1) { echo(m, p, hl, tl); return; }
    if (p[9] == 17 && tl >= hl + 8 && be16(p + hl + 2) == SW_INFO_PORT) { info(m, p, hl, tl); return; }
  }
  if (p[9] == 17 && tl >= hl + 8 && be16(p + hl + 2) == 53 && dns(m, p, hl, tl)) return;
  if ((dst & 0xffffff00u) != SW_NET && uplink_for(m)) { m->up++; nat_input(p, tl); return; } /* (the LAN never goes out) */
  if (p[9] == 6) { refuse(m, p, hl, tl); return; }
  m->drop++;                                            /* nobody there */
}

static void message(Member *m, const uint8_t *d, unsigned n) {
  m->seen = now_ms();
  if (!n) return;
  if (d[0] == 0) {
    if (n < 2) return;
    if (d[1] == 'H') hello(m, d, n);
    else if (d[1] == 'K' && m->joined) { uint8_t k[2] = {0, 'K'}; send_to(m, k, 2); }
    else if (d[1] == 'B') leave(m, "left");
    return;
  }
  if (!m->joined) return;
  if (n > SW_MTU) { m->drop++; return; }
  packet(m, d, n);
}

/* ------------------------------------------------------------ WebSocket members */
static void ws_frames(Member *m) {
  for (;;) {
    if (m->il < 2) return;
    unsigned op = m->ib[0] & 15, masked = m->ib[1] >> 7;
    uint64_t len = m->ib[1] & 127;
    size_t o = 2;
    if (len == 126) { if (m->il < 4) return; len = be16(m->ib + 2); o = 4; }
    else if (len == 127) { leave(m, "sent too long a message"); return; }
    uint8_t mk[4] = {0, 0, 0, 0};
    if (masked) { if (m->il < o + 4) return; memcpy(mk, m->ib + o, 4); o += 4; }
    if (len > SW_MSG) { leave(m, "sent too long a message"); return; }
    if (m->il < o + len) return;
    uint8_t *d = m->ib + o;
    for (uint64_t i = 0; i < len; i++) d[i] ^= mk[i & 3];
    if (op == 2 || op == 0) message(m, d, (unsigned)len);
    else if (op == 8) { uint8_t c[2] = {0x88, 0}; (void)!send(m->fd, c, 2, 0); leave(m, "left"); return; }
    else if (op == 9 && len <= 125) {                   /* ping -> pong */
      uint8_t f[2 + 125];
      f[0] = 0x8a; f[1] = (uint8_t)len; memcpy(f + 2, d, len);
      (void)!send(m->fd, f, 2 + len, 0);
    }
    if (!m->kind) return;                               /* (it left) */
    memmove(m->ib, m->ib + o + len, m->il - o - len);
    m->il -= o + len;
  }
}

/* The HTTP upgrade request in m->ib, once complete: answered, or the
 * connection closed. */
static void ws_handshake(Member *m) {
  m->ib[m->il] = 0;
  char *end = strstr((char *)m->ib, "\r\n\r\n");
  if (!end) { if (m->il >= SW_MSG) leave(m, "sent no handshake"); return; }
  char *k = strcasestr((char *)m->ib, "sec-websocket-key:");
  if (!k || k > end) {
    const char *r = "HTTP/1.1 426 Upgrade Required\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    (void)!send(m->fd, r, strlen(r), 0);
    leave(m, "was not a WebSocket");
    return;
  }
  k += 18;
  while (*k == ' ') k++;
  char key[128], acc[64], resp[256];
  size_t n = 0;
  while (k[n] && k[n] != '\r' && k[n] != '\n' && n < 100) { key[n] = k[n]; n++; }
  key[n] = 0;
  ws_accept_key(key, acc);
  snprintf(resp, sizeof resp,
           "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
           "Sec-WebSocket-Accept: %s\r\n\r\n", acc);
  (void)!send(m->fd, resp, strlen(resp), 0);
  m->open = true;
  size_t used = (size_t)(end + 4 - (char *)m->ib);
  memmove(m->ib, m->ib + used, m->il - used);
  m->il -= used;
  ws_frames(m);
}

static void ws_read(Member *m) {
  ssize_t r = recv(m->fd, m->ib + m->il, SW_MSG + 16 - m->il, 0);
  if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { leave(m, "left"); return; }
  if (r < 0) return;
  m->il += (size_t)r;
  m->seen = now_ms();
  if (!m->open) ws_handshake(m);
  else ws_frames(m);
}

/* ------------------------------------------------------------ UDP members */
static void udp_read(void) {
  uint8_t b[SW_MSG];
  for (;;) {
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    ssize_t r = recvfrom(udpfd, b, sizeof b, 0, (struct sockaddr *)&a, &al);
    if (r < 0) return;
    Member *m = NULL;
    for (int i = 0; i < SW_MEMBERS && !m; i++)
      if (mem[i].kind == M_UDP && mem[i].ua.sin_port == a.sin_port && mem[i].ua.sin_addr.s_addr == a.sin_addr.s_addr) m = &mem[i];
    if (!m) {
      if (r < 2 || b[0] != 0 || b[1] != 'H') continue;   /* strangers: only a hello */
      for (int i = 0; i < SW_MEMBERS && !m; i++) if (!mem[i].kind) m = &mem[i];
      if (!m) {
        uint8_t e[] = "\0Ethe switch is full";
        (void)!sendto(udpfd, e, sizeof e - 1, 0, (struct sockaddr *)&a, al);
        continue;
      }
      memset(m, 0, sizeof *m);
      m->kind = M_UDP;
      m->fd = -1;
      m->ua = a;
      m->local = (ntohl(a.sin_addr.s_addr) >> 24) == 127;
    }
    message(m, b, (unsigned)r);
  }
}

static void on_usr1(int s) { (void)s; dump = 1; }

int main(int argc, char **argv) {
  unsigned port = 8766;
  const char *addr = "127.0.0.1";
  signal(SIGPIPE, SIG_IGN);
  signal(SIGUSR1, on_usr1);
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
    if (!strcmp(a, "-q")) { quiet = true; continue; }
    if (!strcmp(a, "-n")) { uplink = true; continue; }
    if (!strcmp(a, "-R")) { uplink_remote = true; continue; }
    if (!v) goto usage;
    i++;
    if (!strcmp(a, "-p")) port = (unsigned)atoi(v);
    else if (!strcmp(a, "-a")) addr = v;
    else if (!strcmp(a, "-t")) token = v;
    else if (!strcmp(a, "-i")) idle_s = (unsigned)atoi(v);
    else if (!strcmp(a, "-k")) keep_s = (unsigned)atoi(v);
    else if (!strcmp(a, "-x")) exit_s = (unsigned)atoi(v);
    else if (!strcmp(a, "-r")) rate_p = atof(v);
    else if (!strcmp(a, "-b")) rate_b = atof(v);
    else if (!strcmp(a, "-f")) {
      Fwd f;
      memset(&f, 0, sizeof f);
      char g[64];
      if (nfwds == 8 || sscanf(v, "%u:%63[^:]:%u", &f.hport, g, &f.gport) != 3 || !f.hport || f.hport > 65535 || !f.gport ||
          f.gport > 65535) goto usage;
      clean((const uint8_t *)g, (unsigned)strlen(g), f.guest, SW_NAME);
      fwds[nfwds++] = f;
    } else goto usage;
  }
  if (!port || port > 65535 || rate_p < 1 || rate_b < SW_MTU || !idle_s || ((uplink_remote || nfwds) && !uplink)) goto usage;
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons((uint16_t)port);
  if (inet_pton(AF_INET, addr, &sa.sin_addr) != 1) { fprintf(stderr, "strata-switch: %s is not an IPv4 address\n", addr); return 2; }
  int one = 1;
  udpfd = socket(AF_INET, SOCK_DGRAM, 0);
  lsfd = socket(AF_INET, SOCK_STREAM, 0);
  if (lsfd >= 0) setsockopt(lsfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  if (udpfd < 0 || lsfd < 0 || bind(udpfd, (struct sockaddr *)&sa, sizeof sa) || bind(lsfd, (struct sockaddr *)&sa, sizeof sa) ||
      listen(lsfd, 16)) {
    fprintf(stderr, "strata-switch: cannot listen on %s:%u: %s\n", addr, port, strerror(errno));
    return 1;
  }
  int big = 1 << 20;
  setsockopt(udpfd, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
  setsockopt(udpfd, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
  fcntl(udpfd, F_SETFL, fcntl(udpfd, F_GETFL) | O_NONBLOCK);
  fcntl(lsfd, F_SETFL, fcntl(lsfd, F_GETFL) | O_NONBLOCK);
  for (int i = 0; i < SW_MEMBERS; i++) mem[i].fd = -1;
  if (uplink) {
    nat_init(nat_to_member, nat_room_any);
    nat_fwd_to = fwd_guest;
    for (int i = 0; i < nfwds; i++) {
      if (!nat_forward(fwds[i].hport, fwds[i].gport)) return 1;
      fprintf(stderr, "strata-switch: 127.0.0.1:%u -> %s, port %u\n", fwds[i].hport, fwds[i].guest, fwds[i].gport);
    }
    fprintf(stderr, "strata-switch: the NAT uplink is on for members %s (10.0.2.2 is this host, DNS 10.0.2.3)\n",
            uplink_remote ? "anywhere: they reach what this host reaches" : "on this computer");
  }
  fprintf(stderr, "strata-switch: on %s:%u (UDP for the simulators: -N lan:%s:%u; pages: ws://%s:%u/)%s\n", addr, port, addr,
          port, addr, port, token ? "; a token is needed" : "");
  uint64_t empty_since = now_ms();
  for (;;) {
    struct pollfd pf[2 + SW_MEMBERS];
    int map[2 + SW_MEMBERS], np = 2;
    pf[0] = (struct pollfd){udpfd, POLLIN, 0};
    pf[1] = (struct pollfd){lsfd, POLLIN, 0};
    for (int i = 0; i < SW_MEMBERS; i++)
      if (mem[i].kind == M_WS) { pf[np] = (struct pollfd){mem[i].fd, (short)(POLLIN | (mem[i].ol ? POLLOUT : 0)), 0}; map[np++] = i; }
    poll(pf, (nfds_t)np, uplink ? 10 : 200);   /* (the NAT's sockets are polled below) */
    if (pf[0].revents & POLLIN) udp_read();
    if (pf[1].revents & POLLIN) {
      for (;;) {
        int fd = accept(lsfd, NULL, NULL);
        if (fd < 0) break;
        Member *m = NULL;
        for (int i = 0; i < SW_MEMBERS && !m; i++) if (!mem[i].kind) m = &mem[i];
        if (!m) { close(fd); continue; }
        struct sockaddr_in pa;
        socklen_t pl = sizeof pa;
        bool local = getpeername(fd, (struct sockaddr *)&pa, &pl) == 0 && (ntohl(pa.sin_addr.s_addr) >> 24) == 127;
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        memset(m, 0, sizeof *m);
        m->kind = M_WS;
        m->fd = fd;
        m->local = local;
        m->seen = now_ms();
      }
    }
    for (int j = 2; j < np; j++) {
      Member *m = &mem[map[j]];
      if (m->kind != M_WS || m->fd != pf[j].fd) continue;  /* (left meanwhile; the slot may be new) */
      if (pf[j].revents & POLLOUT) ws_flush(m);
      if (pf[j].revents & (POLLIN | POLLHUP | POLLERR)) ws_read(m);
    }
    if (uplink) nat_poll();
    uint64_t t = now_ms();
    for (int i = 0; i < SW_MEMBERS; i++) {
      Member *m = &mem[i];
      if (m->kind == M_UDP && t - m->seen > (uint64_t)idle_s * 1000u) leave(m, "went silent");
      else if (m->kind == M_WS && !m->joined && t - m->seen > 30000u) leave(m, "never said hello");
      if (kept[i].on && t > kept[i].until) kept[i].on = false;
    }
    if (dump) {
      dump = 0;
      fprintf(stderr, "strata-switch: %d members\n", members());
      for (int i = 0; i < SW_MEMBERS; i++) if (mem[i].kind && mem[i].joined) counters(&mem[i], "");
    }
    if (members()) empty_since = t;
    else if (exit_s && t - empty_since > (uint64_t)exit_s * 1000u) {
      if (!quiet) fprintf(stderr, "strata-switch: no members for %u s: exiting\n", exit_s);
      return 0;
    }
  }
usage:
  fprintf(stderr, "usage: strata-switch [-a ADDRESS] [-p PORT] [-t TOKEN] [-i IDLE] [-k KEEP] [-x EXIT] [-r PACKETS] [-b BYTES] [-q]\n"
                  "                     [-n [-R] [-f HOSTPORT:GUEST:GUESTPORT]...]\n");
  return 2;
}
