/* strata-emu: architectural reference emulator for the Strata prototype.
 *
 *   strata-emu [-c ncores] [-t trace.txt] [-m max_steps] [-d disk.img]
 *              [-i input.txt] [-b steps] [-T real|virtual] [-g none]
 *              [-F frame.ppm] [-z scale] [-r WxH] [-H] [-N mode] [-a] [-A sound.wav]
 *              [-J|-j] image.stx
 *
 * This is the ISA's sequential semantics written as code: every transfer
 * completes at the instant it issues, so tags are never busy and nothing
 * ever stalls on a Local Store range. Cores are interleaved one instruction
 * at a time; a core blocked on ctake (empty inbox) or cgive (full inbox)
 * yields its turn. With the JIT (emu/jit/, the default unless tracing or
 * using the virtual timer) a core runs a quantum of steps per turn.
 *
 * The RTL must produce the same console output, the same per-core
 * instruction trace and the same per-core halt state for any program whose
 * results do not depend on timing-visible behaviour:
 *   - the cycle and stalls CSRs, tpoll, and CCR.PTRAP traps;
 *   - which sender an any-sender `ctake` (or `cpoll`) sees first when more
 *     than one node may give to the same core at once;
 *   - the interleaving of output from different cores on one device, unless
 *     the cores serialise it by handing a capability around. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../asm/isa.h"
#include "../common/stx.h"
#include "../common/platform.h"
#include "../common/display.h"
#include "../common/sound.h"
#include "../common/net.h"
#include "jit/jit.h"

#define MAXCORES 15 /* + the block device = 16 inbox senders, the width of cpoll/tany masks */
#define NCAPS 16
#define CTABMAX CTAB_MAX /* save-table entries at most; ctab_size of them exist (-S) */
#define NXMAP ((int)NXMAP_MAX) /* overlay map entries at most; nxmap of them exist (-X) */
#define NGRAN3 (T3_BYTES >> GRAN_SHIFT) /* revocation granules of T3 */
#define NGRAN2 (T2_BYTES >> GRAN_SHIFT) /* ... and of T2 (after T3's in the table) */
#define GMASK ((uint64_t)GRAN_BYTES - 1)
#define IQ 4      /* block device inbox depth */
#define SQ 2      /* inbox depth per sender */
#define MAXNODES (MAXCORES + 1)
#define NPEND 4   /* device reads one core may have waiting at once (the RTL queue depth) */

enum { SP_NONE = 0, SP_T2 = 2, SP_T3 = 3, SP_DEV = 4, SP_CORE = 5, SP_EP = 6 };
enum { P_R = 1, P_W = 2, P_X = 4, P_A = 8, P_D = 16, P_V = 32 };
enum {
  C_ILLEGAL = 1, C_LSFAULT, C_CAPINV, C_PERM, C_BOUNDS, C_XALIGN, C_IFAULT, C_XMISS, C_PEND, C_CAPOP,
  C_PRIV, C_HALT, C_STOP, C_SVC, C_DMISS,
};

typedef struct {
  bool valid;
  uint8_t space, perms;
  uint64_t base, len;
  bool rv;      /* revocable: live only while its granule's generation is gen */
  uint16_t gen; /* revocable: the generation of the granule holding base when it was
                 * made; a revoker (P_V): the permissions crevoke / cundom give */
  uint32_t id;  /* the debugger's provenance id (emu/debug.c); 0 unless debugging */
} Cap;
/* (capability literals below leave the debugger's id at 0) */
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"


/* The revocation granules of system memory (T3) and the cluster store (T2),
 * shared by all cores: a generation each, and a HEAD bit marking the first
 * granule of a unit (a range made revocable or revoked as one, see cdom). */
static uint16_t ggen[NGRAN3 + NGRAN2];
static bool ghead[NGRAN3 + NGRAN2];

/* the table index of the granule holding byte `a` of a memory space, -1 if none */
static int gidx(uint8_t space, uint64_t a) {
  if (space == SP_T3) return a < T3_BYTES ? (int)(a >> GRAN_SHIFT) : -1;
  if (space == SP_T2) return a < T2_BYTES ? (int)(NGRAN3 + (a >> GRAN_SHIFT)) : -1;
  return -1;
}

/* A capability can be used only while valid and, if it is revocable, while
 * the granule holding its base still has the generation it was made under. */
static bool live(Cap k) {
  if (!k.valid || !k.rv) return k.valid;
  int g = gidx(k.space, k.base);
  return g >= 0 && ggen[g] == k.gen;
}
/* a revoker: a live capability with V (revokers are never revocable themselves) */
static bool revoker(Cap k) { return live(k) && (k.perms & P_V) && !k.rv; }

/* Revokes the units the granules [a, b) touch (b > a): every one of their
 * granules gets the generation one past the highest among them, so every
 * revocable capability based there dies, and [a, b) becomes a unit of its
 * own (the parts of touched units outside it become units too). Returns
 * the new generation. */
static uint16_t revoke_units(int a, int b) {
  int lo0 = a < (int)NGRAN3 ? 0 : (int)NGRAN3, end = a < (int)NGRAN3 ? (int)NGRAN3 : (int)(NGRAN3 + NGRAN2);
  int lo = a, hi = b;
  while (lo > lo0 && !ghead[lo]) lo--; /* back to the start of the unit holding a */
  while (hi < end && !ghead[hi]) hi++; /* on to the end of the unit holding b - 1 */
  uint16_t m = 0;
  for (int k = lo; k < hi; k++)
    if (ggen[k] > m) m = ggen[k];
  m++;
  for (int k = lo; k < hi; k++) {
    ggen[k] = m;
    ghead[k] = k == lo || k == a || k == b;
  }
  return m;
}

typedef struct {
  Cap cap;
  int from; /* sender node */
} Gift;

/* A device read that cannot complete yet (console input, the break port,
 * timer WAIT, VSYNC, the pointer's EVENT) stays in flight: its tag is busy and loads/stores over
 * its bytes wait, exactly as the hardware behaves. `port` is the port it
 * reads, `target` the tick at which a VSYNC completes, `seq` its issue order
 * (the oldest waiting read is served first). */
typedef struct { bool on; int tag; uint64_t ls, len, port, target, seq; } Pending;

typedef struct {
  int id;
  bool halted, blocked, traced;
  uint64_t pc, x[32];
  /* The Local Store windows (wdata, wstack, wcode CSRs) as user mode sees
   * them now, per 1/64 of each store: what to add to an address to relocate
   * it, or WIN_BAD (outside every window). All zero in supervisor mode and
   * with no window enabled; win_sync() keeps them current. */
  int64_t drel[64], irel[64];
  uint64_t wcsr[3];
  int wstate; /* what drel/irel hold: 0 zeros, 1 the user windows, 2 stale */
  Cap caps[NCAPS], ctab[CTABMAX];
  bool xm_v[NXMAP];
  uint8_t xm_sp[NXMAP];
  uint64_t xm_far[NXMAP], xm_ils[NXMAP];
  uint64_t instret, ccr, ttag, tdata, tgeom, scratch, takefrom;
  uint64_t corebase, corecount; /* the core window of a supervised program */
  bool user, spp_user;          /* current mode; the mode eret returns to (supervisor) */
  uint64_t s_cause, s_epc, s_tval, s_tvec, sscratch; /* supervisor trap state */
  uint64_t u_cause, u_epc, u_tval, u_tvec;           /* user trap state */
  uint64_t hz_base, hz_span;    /* the D-LS bytes of the device reads in flight, for the fast paths (hazard_set) */
  bool ipend;                   /* a stop request is pending */
  bool reset_req;               /* a reset request is pending (taken in any mode) */
  Pending pend[NPEND];          /* in-flight device reads */
  uint64_t xslot;               /* log2 bytes of an overlay slot; 0 = exact-match mapping */
  uint8_t dls[DLS_BYTES], ils[ILS_BYTES]; /* the largest stores; dls_size / ils_size of them exist (-L) */
  /* the capability inbox: a small queue per sender, so that one sender can
   * never fill the inbox and block a gift another `ctake cd, rs` waits for */
  Cap inbox[MAXNODES][SQ];
  int iq_cnt[MAXNODES];
} Core;

#include "debug.h" /* the debug engine's hooks (--debug; emu/debug.c) */

/* ------------------------------------------------------------ devices */

static uint8_t plat_rom[PLAT_LEN_MAX];
static unsigned plat_len = PLAT_LEN; /* an entry shorter without the map, longer with the sound device */
static bool pmap_present = true; /* the machine has the written-page map (not with --no-pmap) */
static uint64_t pmap[PMAP_WINDOW / 8]; /* a word per granule of T3, a bit per page: written since cleared */
static uint64_t pmap_l, pmap_w; /* the word latched by a read, the bits a write is clearing */
static uint8_t blk_rom[BLK_IDENT_LEN];
static uint8_t *disk;
static uint64_t disk_blocks = 2048;

/* block device 0: submission bytes, pending commands, capability inbox,
 * completion entries */
static uint8_t sq_buf[32];
static int sq_fill;
static uint8_t sq_cmds[BLK_QDEPTH][32];
static int sq_from[BLK_QDEPTH]; /* the core that submitted each queued command */
static int sq_head, sq_cnt;
static Gift blk_inbox[IQ];
static int bi_head, bi_cnt;
static uint8_t cq[BLK_QDEPTH][16];
static int cq_head, cq_cnt, cq_byte;
static Gift blk_out; /* a capability waiting to be returned */
static int blk_out_to = -1;

/* timer and framebuffer controller */
static bool virtual_time;       /* -T virtual: NOW = rounds / 100 */
static uint64_t rounds;         /* machine rounds: every live core gets one step */
static uint64_t tmr_deadline;   /* DEADLINE */
static uint64_t tmr_wbuf;       /* DEADLINE bytes written so far (takes effect at byte 7) */
static uint64_t tmr_lnow, tmr_ldl; /* NOW and DEADLINE, latched when their byte 0 is read */
static uint64_t ptr_lstate;        /* the pointer's STATE, latched when its byte 0 is read */
static int npending;            /* pending device reads, machine wide */
static uint64_t slow_events = 1; /* counts what can unblock a core: completed device reads, steps of step() */
static uint64_t pend_seq;
static uint64_t net_lstat;      /* network STATUS, latched when its byte 0 is read */

static Core cores[MAXCORES];
static const uint8_t *boot_ils, *boot_dls; /* the boot image, to reload a reset core's Local Stores */
static int ncores = 4;
static uint64_t ctab_size = CTAB_DEF; /* capability save-table entries per core (-S) */
static unsigned nxmap = NXMAP_DEF;    /* overlay map entries per core (-X) */
static uint64_t dls_size = DLS_BYTES, ils_size = ILS_BYTES; /* each core's Local Stores, bytes (-L) */
static uint8_t *t2, *t3;
static unsigned t2_kib = T2_BYTES / 1024; /* the cluster store the platform table describes (--t2-kib) */
static FILE *trace;
static bool faulted;

/* ------------------------------------------------------------ helpers */

static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static void wr64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static int64_t sext(uint64_t v, int bits) { return (int64_t)(v << (64 - bits)) >> (64 - bits); }

static uint8_t *far_ptr(uint8_t space, uint64_t addr) {
  if (space == SP_T2) return t2 + (addr & (T2_BYTES - 1) & ~7ull);
  if (space == SP_T3) return t3 + (addr & (T3_BYTES - 1) & ~7ull);
  return NULL;
}

/* --bus-stats FILE: every far-bus transaction counted by who issued it (core,
 * mode, pc, the link register ra, capability length) and where it went (operation, space, address),
 * with the bus cycles the RTL's far bus would spend on it: a memory burst is
 * the target's start-up latency (T3 20, T2 4) and a beat per 8 bytes, an
 * atomic the latency and 3 more, a device transfer a cycle per byte. One line
 * per distinct key at exit; tools/busstats.py sums them. */
#define BUS_LAT(space) ((space) == SP_T2 ? 4u : (space) == SP_T3 ? 20u : 1u)
enum { BS_GET, BS_PUT, BS_GETX, BS_AMO, BS_BLKRD, BS_BLKWR };
typedef struct { uint64_t pc, ra, far, caplen; uint32_t core, user, op, space; uint64_t n, bytes, cyc; } BusRec;
static BusRec *bus_tab;
static size_t bus_cap, bus_used;
static const char *bus_path;
static uint64_t bus_t2_lines[T2_BYTES / 64 / 64]; /* the 64-byte lines of T2 ever touched */

static void bus_count(int core, bool user, uint64_t pc, uint64_t ra, unsigned op, unsigned space, uint64_t far, uint64_t len,
                      uint64_t caplen) {
  if (!bus_path) return;
  if (space == SP_T2)
    for (uint64_t a = far & ~63ull; a < far + (len ? len : 8) && a < T2_BYTES; a += 64)
      bus_t2_lines[a >> 12] |= 1ull << (a >> 6 & 63);
  uint64_t cyc = op == BS_AMO ? BUS_LAT(space) + 3 : space == SP_DEV ? len : BUS_LAT(space) + len / 8;
  uint64_t fk = space == SP_DEV || op == BS_AMO ? far : far >> 12 << 12; /* a transfer: by 4 KiB page */
  if (bus_used * 2 >= bus_cap) {
    size_t oc = bus_cap;
    BusRec *ot = bus_tab;
    bus_cap = oc ? oc * 2 : 1 << 16;
    bus_tab = calloc(bus_cap, sizeof *bus_tab);
    bus_used = 0;
    for (size_t i = 0; i < oc; i++)
      if (ot[i].n) {
        size_t h = ((ot[i].pc ^ ot[i].ra << 20) * 0x9e3779b97f4a7c15ull ^ ot[i].far * 31 ^ ot[i].core ^ ot[i].op << 8) & (bus_cap - 1);
        while (bus_tab[h].n) h = (h + 1) & (bus_cap - 1);
        bus_tab[h] = ot[i];
        bus_used++;
      }
    free(ot);
  }
  size_t h = ((pc ^ ra << 20) * 0x9e3779b97f4a7c15ull ^ fk * 31 ^ (uint64_t)core ^ (uint64_t)op << 8) & (bus_cap - 1);
  for (;; h = (h + 1) & (bus_cap - 1)) {
    BusRec *r = &bus_tab[h];
    if (!r->n) {
      *r = (BusRec){pc, ra, fk, caplen, (uint32_t)core, user, op, space, 0, 0, 0};
      bus_used++;
    } else if (r->pc != pc || r->ra != ra || r->far != fk || r->caplen != caplen || r->core != (uint32_t)core || r->user != user ||
               r->op != op || r->space != space)
      continue;
    r->n++, r->bytes += len, r->cyc += cyc;
    return;
  }
}

static void bus_dump(void) {
  FILE *f = fopen(bus_path, "w");
  if (!f) { perror(bus_path); return; }
  fprintf(f, "# core user pc ra op space far caplen n bytes cycles\n");
  for (size_t i = 0; i < bus_cap; i++) {
    BusRec *r = &bus_tab[i];
    if (r->n)
      fprintf(f, "%u %u %llx %llx %u %u %llx %llx %llu %llu %llu\n", r->core, r->user, (unsigned long long)r->pc,
              (unsigned long long)r->ra, r->op,
              r->space, (unsigned long long)r->far, (unsigned long long)r->caplen, (unsigned long long)r->n,
              (unsigned long long)r->bytes, (unsigned long long)r->cyc);
  }
  unsigned lines = 0;
  for (unsigned i = 0; i < T2_BYTES / 64 / 64; i++) lines += (unsigned)__builtin_popcountll(bus_t2_lines[i]);
  fprintf(f, "# t2-lines-touched %u\n", lines);
  for (unsigned i = 0; i < T2_BYTES / 64 / 64; i++)
    if (bus_t2_lines[i]) fprintf(f, "# t2-page %x %u\n", i << 12, (unsigned)__builtin_popcountll(bus_t2_lines[i]));
  fclose(f);
}

/* A word written to far memory: a write into the framebuffer window feeds
 * the live scanout (and opens the window the first time). */
static inline void far_wrote(uint8_t space, uint64_t addr) {
  if (dbg_on) dbg_far_written(space, addr);
  if (space != SP_T3) return;
  addr &= (T3_BYTES - 1) & ~7ull;
  pmap[addr >> 18] |= 1ull << (addr >> 12 & 63); /* the written-page map */
  if (addr >= FB_BASE && addr < (uint64_t)FB_BASE + FB_SIZE) host_fb_touch((uint32_t)(addr - FB_BASE), 8);
}

static void setx(Core *c, unsigned r, uint64_t v) { if (r) c->x[r] = v; }

static uint64_t le(const uint8_t *p, int n) {
  uint64_t v = 0;
  for (int i = 0; i < n; i++) v |= (uint64_t)p[i] << (8 * i);
  return v;
}

#ifdef STRATA_MSGSTATS
/* make bench-store: the messages each core sent (4 KiB buffers put into an
 * inbox, requests and replies) and the commands to the block device, printed
 * at exit when STRATA_MSGSTATS is set (tools/bench-store.sh) */
static unsigned long long st_msgs[64], st_blk;
static void st_dump(void) {
  unsigned long long t = 0;
  fprintf(stderr, "msgstats:");
  for (int i = 0; i < 16; i++) { t += st_msgs[i]; fprintf(stderr, " %llu", st_msgs[i]); }
  fprintf(stderr, " total %llu blk %llu\n", t, st_blk);
}
#endif
#ifdef STRATA_LSSTATS
/* make ls-stats: what StrataOS's context switches move, and what they would
 * move if the hardware told the dispatcher which 1 KiB segments of the D-LS
 * were written (doc/ls-switch.md). Printed at exit when STRATA_LSSTATS is set.
 * The switch's transfers are recognised by shape (supervisor mode, D-LS
 * addresses of the StrataOS layout): the save puts [0, extent) and the live
 * stack; a restore from another process gets [0, 0xA000) and [0xE000,
 * 0x10000); a thread's first load then gets the image's data section; a
 * thread coming back to its own bytes gets its extent and stack; tgetx in
 * supervisor mode is code. The model keeps, per thread (keyed by its save
 * area's address), F = the segments its save area may hold non-zero, and per
 * core L = the segments the D-LS may hold non-zero bytes of its occupant in:
 * a save moves the written segments of the extent and the stack, a restore
 * from another process moves F(in) | L. */
#define LSS_SEGS 64
#define LSS_KMASK 0x00ffff0000000000ull /* 0xA000..0xDFFF: the dispatcher's data */
typedef struct { uint64_t key, f; } LssThr;
static LssThr lss_thr[4096];
static struct {
  uint64_t dirty, l, inkey, codelen, prevcode, touch, need;
  bool fresh; /* no user instruction since a restore from another process */
  unsigned long long sw, same, save, rest, code, msave, mrest, msave4, mrest4, fit, fitk, other, mlazy, traps;
} lss[MAXCORES];
static uint64_t lss_seg(uint64_t a) { return a / (dls_size / LSS_SEGS); }
static uint64_t lss_mask(uint64_t ls, uint64_t len) {
  if (!len) return 0;
  uint64_t a = lss_seg(ls), b = lss_seg(ls + len - 1), m = 0;
  for (uint64_t i = a; i <= b && i < LSS_SEGS; i++) m |= 1ull << i;
  return m & ~LSS_KMASK;
}
static uint64_t *lss_f(uint64_t key) {
  size_t h = (key * 0x9e3779b97f4a7c15ull) >> 52;
  while (lss_thr[h].key && lss_thr[h].key != key) h = (h + 1) & 4095;
  lss_thr[h].key = key;
  return &lss_thr[h].f;
}
static uint64_t lss_x4(uint64_t m) { /* the same, in 4 KiB pages */
  uint64_t r = 0;
  for (int i = 0; i < LSS_SEGS; i += 4)
    if (m >> i & 15) r |= 15ull << i;
  return r & ~LSS_KMASK;
}
static void lss_store(Core *c, uint64_t ls, uint64_t len) {
  if (c->id) lss[c->id].dirty |= lss_mask(ls, len), lss[c->id].touch |= lss_mask(ls, len);
}
static void lss_load(Core *c, uint64_t ls, uint64_t len) {
  if (c->id && c->user) lss[c->id].touch |= lss_mask(ls, len);
}
static void lss_lazy(typeof(&lss[0]) k) { /* a lazy restore: only the segments of F | L the thread touched */
  uint64_t t = k->touch & k->need;
  k->mlazy += (unsigned long long)__builtin_popcountll(t) * (dls_size / LSS_SEGS);
  k->traps += (unsigned long long)__builtin_popcountll(t);
  k->need = 0;
}
static FILE *lss_log; /* STRATA_LSLOG=FILE: the switch's transfers, one per line (tools/ls-windows.py) */
static void lss_xfer(Core *c, unsigned sub, uint64_t ls, uint64_t far, uint64_t len) {
  if (!c->id || !len) return;
  typeof(&lss[0]) k = &lss[c->id];
  if (lss_log && !c->user && !(ls >= 0xA000 && ls < 0xE000 && sub != XF_GETX))
    fprintf(lss_log, "%c %d %llx %llx %llx %llx\n", "GPX"[sub], c->id, (unsigned long long)far, (unsigned long long)ls,
            (unsigned long long)len, (unsigned long long)k->dirty);
  uint64_t seg = dls_size / LSS_SEGS, m = lss_mask(ls, len);
  if (c->user) { k->touch |= m; if (sub == XF_GET) k->dirty |= m; return; }
  if (sub == XF_GETX) { k->code += len; k->codelen = len; return; }
  if (ls >= 0xA000 && ls < 0xE000) return; /* the dispatcher's own data */
  if (sub == XF_PUT) { /* the save: data at 0, then the stack */
    if (ls == 0) k->inkey = far, lss_lazy(k);
    uint64_t *f = lss_f(k->inkey), w = k->dirty & m;
    k->save += len;
    k->msave += (unsigned long long)__builtin_popcountll(w) * seg;
    k->msave4 += (unsigned long long)__builtin_popcountll(lss_x4(w)) * seg;
    *f |= w;
    k->l = *f | k->dirty;
    return;
  }
  if (ls == 0 && len == 0xA000) { /* a restore from another process */
    uint64_t *f = lss_f(far), need = (*f | k->l) & ~LSS_KMASK;
    k->sw++, k->rest += len;
    k->mrest += (unsigned long long)__builtin_popcountll(need) * seg;
    k->mrest4 += (unsigned long long)__builtin_popcountll(lss_x4(need)) * seg;
    unsigned fin = (unsigned)__builtin_popcountll(*f), fout = (unsigned)__builtin_popcountll(k->l);
    if ((fin + fout) * seg <= 0xC000 && k->codelen + k->prevcode <= 0x8000) k->fit++; /* both would fit side by side */
    if ((fin + fout) * seg <= 0xC000) k->fitk++;
    lss_lazy(k);
    k->need = need, k->touch = 0;
    k->inkey = far, k->l = *f, k->dirty = 0, k->fresh = true;
    return;
  }
  if (ls == 0xE000 && len == 0x2000 && k->fresh) { k->rest += len; return; }
  if (k->fresh) { k->rest += len; k->dirty |= m; return; } /* a first load: the image's data */
  /* a thread back on its own bytes: the D-LS holds them already */
  if (ls == 0 || ls >= 0xE000) { if (ls == 0) k->sw++, k->same++; k->rest += len; k->dirty = 0; return; }
  k->other += len;
}
static void lss_user(Core *c) {
  if (lss[c->id].fresh) { lss[c->id].fresh = false; lss[c->id].prevcode = lss[c->id].codelen; }
}
static void lss_dump(void) {
  unsigned long long t[16] = {0};
  fprintf(stderr, "lsstats: core switches same | today: save restore code KiB | 1K segments: save restore | 4K pages: save restore | fit fit-data | lazy traps\n");
  for (int i = 1; i < MAXCORES; i++) {
    typeof(&lss[0]) k = &lss[i];
    if (!k->sw) continue;
    fprintf(stderr, "lsstats: %d %llu %llu | %llu %llu %llu | %llu %llu | %llu %llu | %llu %llu | %llu %llu\n", i, k->sw,
            k->same, k->save >> 10, k->rest >> 10, k->code >> 10, k->msave >> 10, k->mrest >> 10, k->msave4 >> 10,
            k->mrest4 >> 10, k->fit, k->fitk, k->mlazy >> 10, k->traps);
    unsigned long long v[] = {k->sw, k->same, k->save, k->rest, k->code, k->msave, k->mrest, k->msave4, k->mrest4, k->fit,
                              k->fitk, k->mlazy, k->traps};
    for (int j = 0; j < 13; j++) t[j] += v[j];
  }
  fprintf(stderr, "lsstats: all %llu %llu | %llu %llu %llu | %llu %llu | %llu %llu | %llu %llu | %llu %llu\n", t[0], t[1],
          t[2] >> 10, t[3] >> 10, t[4] >> 10, t[5] >> 10, t[6] >> 10, t[7] >> 10, t[8] >> 10, t[9], t[10], t[11] >> 10, t[12]);
}
#endif
static bool inbox_push(Core *dst, Cap cap, int from) {
#ifdef STRATA_MSGSTATS
  if (cap.space == SP_T3 && cap.len == 4096 && from >= 0 && from < 64) st_msgs[from]++;
#endif
  if (dst->iq_cnt[from] == SQ) return false;
  dst->inbox[from][dst->iq_cnt[from]++] = cap;
  if (dbg_on) dbg_inbox(dst, &cap, from); /* (StrataOS's messages: emu/debug_msg.c) */
  return true;
}

/* Runs block-device commands while a command and a capability are both
 * waiting, the completion queue has room and no capability is waiting to be
 * returned. Data moves between the disk and the far memory the capability
 * names; the capability goes back to the core named in the command. */
/* Is there a queued command whose submitter is this core? */
static bool blk_has_cmd(int from) {
  for (int i = 0; i < sq_cnt; i++)
    if (sq_from[(sq_head + i) % BLK_QDEPTH] == from) return true;
  return false;
}

/* Remove, and return into *g, the oldest inbox buffer whose sender is `from`;
 * -1 if none, 0 if removed (the ring is compacted). */
static int blk_take_buf(int from, Gift *g) {
  for (int i = 0; i < bi_cnt; i++) {
    int idx = (bi_head + i) % IQ;
    if (blk_inbox[idx].from != from) continue;
    *g = blk_inbox[idx];
    for (int j = i; j > 0; j--) /* close the gap: shift the earlier entries up */
      blk_inbox[(bi_head + j) % IQ] = blk_inbox[(bi_head + j - 1) % IQ];
    bi_head = (bi_head + 1) % IQ;
    bi_cnt--;
    return 0;
  }
  return -1;
}

/* The disk beyond this run, and its power (for tests of what a file system
 * leaves on the disk when the power goes in the middle of writing):
 *   -w FILE          the disk as it is at the end is written to FILE
 *   --disk-cut N     the power goes when N blocks have been written (in the
 *                    middle of a command if that is where N falls): the
 *                    disk is written to the -w file and the emulator ends
 *   --disk-cache S   the device has a volatile write cache: at the cut each
 *                    block written since the last FLUSH is, by a random
 *                    choice seeded with S, either on the disk or lost */
static const char *disk_out_path;
static bool disk_cutting, disk_caching;
static uint64_t disk_cut_at, disk_wblocks, disk_cache_seed;
static struct { uint64_t lba; uint8_t old[BLK_BLOCK]; } *disk_unflushed;
static size_t disk_nunflushed, disk_cunflushed;

static void disk_cut(void) {
  uint64_t s = disk_cache_seed * 0x9E3779B97F4A7C15ull + 1, lost = 0;
  for (size_t i = disk_nunflushed; i-- > 0;) { /* newest first, so an older loss wins */
    s ^= s << 13; s ^= s >> 7; s ^= s << 17;
    if (!(s >> 20 & 1)) continue;
    memcpy(disk + disk_unflushed[i].lba * BLK_BLOCK, disk_unflushed[i].old, BLK_BLOCK);
    lost++;
  }
  fflush(stdout);
  fprintf(stderr, "disk: power cut after %llu blocks written", (unsigned long long)disk_wblocks);
  if (disk_caching) fprintf(stderr, " (%llu of the %zu not flushed are lost)", (unsigned long long)lost, disk_nunflushed);
  fputc('\n', stderr);
  if (disk_out_path) stx_disk_save(disk_out_path, disk, disk_blocks);
  exit(0);
}

static void blk_run(void) {
  for (;;) {
    if (blk_out_to >= 0) {
      if (!inbox_push(&cores[blk_out_to], blk_out.cap, blk_out.from)) return;
      blk_out_to = -1;
    }
    if (cq_cnt == BLK_QDEPTH) return;
    /* A buffer may be paired only with a command from the SAME core, so one
     * core cannot slip a buffer under another's command. A buffer whose sender
     * has no pending command is an orphan (a stray gift, e.g. from a hostile
     * guest): return it to its sender rather than pairing it with anyone. */
    if (bi_cnt && !blk_has_cmd(blk_inbox[bi_head].from)) {
      blk_out = (Gift){blk_inbox[bi_head].cap, ncores}; /* back from the device's node */
      blk_out_to = blk_inbox[bi_head].from;
      bi_head = (bi_head + 1) % IQ;
      bi_cnt--;
      continue;
    }
    if (!sq_cnt || !bi_cnt) return;
    int submitter = sq_from[sq_head];
    Gift bg;
    if (blk_take_buf(submitter, &bg) < 0) return; /* the head command's buffer is not here yet */
    uint8_t *cmd = sq_cmds[sq_head];
    sq_head = (sq_head + 1) % BLK_QDEPTH;
    sq_cnt--;
    Cap k = bg.cap;
    unsigned op = cmd[0], reply = cmd[1];
    uint64_t cid = le(cmd + 2, 2), n = le(cmd + 4, 4), lba = le(cmd + 8, 8), off = le(cmd + 16, 8);
    uint64_t bytes = n * BLK_BLOCK;
    int st = BLK_OK;
    if (op != BLK_OP_READ && op != BLK_OP_WRITE && op != BLK_OP_FLUSH) st = BLK_E_OP;
    else if (op != BLK_OP_FLUSH && (n > BLK_MAXCMD || lba > disk_blocks || n > disk_blocks - lba)) st = BLK_E_LBA;
    else if (op != BLK_OP_FLUSH && (off > k.len || bytes > k.len - off || (off & 7))) st = BLK_E_RANGE;
    else if (op != BLK_OP_FLUSH && (k.space != SP_T2 && k.space != SP_T3)) st = BLK_E_PERM;
    else if (op == BLK_OP_READ && !(k.perms & P_W)) st = BLK_E_PERM;
    else if (op == BLK_OP_WRITE && !(k.perms & P_R)) st = BLK_E_PERM;
    if (st == BLK_OK && op != BLK_OP_FLUSH) {
      bus_count(ncores, false, 0, 0, op == BLK_OP_READ ? BS_BLKRD : BS_BLKWR, k.space, k.base + off, bytes, k.len);
      for (uint64_t i = 0; i < bytes; i += 8) {
        uint8_t *fp = far_ptr(k.space, k.base + off + i);
        if (op == BLK_OP_WRITE && i % BLK_BLOCK == 0) { /* a block begins */
          if (disk_cutting && disk_wblocks == disk_cut_at) disk_cut();
          if (disk_caching) {
            if (disk_nunflushed == disk_cunflushed)
              disk_unflushed = realloc(disk_unflushed, (disk_cunflushed = disk_cunflushed ? disk_cunflushed * 2 : 256) * sizeof *disk_unflushed);
            disk_unflushed[disk_nunflushed].lba = lba + i / BLK_BLOCK;
            memcpy(disk_unflushed[disk_nunflushed++].old, disk + lba * BLK_BLOCK + i, BLK_BLOCK);
          }
          disk_wblocks++;
        }
        if (op == BLK_OP_READ) { memcpy(fp, disk + lba * BLK_BLOCK + i, 8); far_wrote(k.space, k.base + off + i); }
        else memcpy(disk + lba * BLK_BLOCK + i, fp, 8);
      }
      if (dbg_on && op == BLK_OP_WRITE) dbg_disk_written(lba * BLK_BLOCK, bytes);
    }
    if (st == BLK_OK && op == BLK_OP_FLUSH) disk_nunflushed = 0;
    uint8_t *e = cq[(cq_head + cq_cnt) % BLK_QDEPTH];
    memset(e, 0, 16);
    plat_put(e, cid, 2);
    plat_put(e + 2, (uint64_t)st, 2);
    plat_put(e + 4, st == BLK_OK ? n : 0, 4);
    cq_cnt++;
    blk_out = (Gift){k, ncores};
    blk_out_to = bg.from; /* the buffer returns to the core that lent it (not the forgeable reply field) */
    (void)reply;
  }
}

/* Timer ticks since power-on: host microseconds, or rounds / 100 (a
 * nominal 100 MHz machine in which every core takes one step per cycle). */
static uint64_t now_ticks(void) { return virtual_time ? rounds / 100 : host_us(); }

/* Completes a pending read: its bytes are byte i of `v` (zero past 8). */
static void pend_fill(Core *c, Pending *p, uint64_t v) {
  for (uint64_t i = 0; i < p->len; i++) c->dls[p->ls + i] = i < 8 ? (uint8_t)(v >> (8 * i)) : 0;
  p->on = false;
  npending--;
  slow_events++;
}

/* The oldest pending read of a port, or NULL. */
static Pending *pend_oldest(uint64_t port, Core **who) {
  Pending *best = NULL;
  for (int i = 0; i < ncores; i++)
    for (int k = 0; k < NPEND; k++) {
      Pending *p = &cores[i].pend[k];
      if (p->on && p->port == port && (!best || p->seq < best->seq)) { best = p; *who = &cores[i]; }
    }
  return best;
}

/* Console input for a read of `len` bytes into c's D-LS: completes it if
 * that many bytes are there (or the input has ended). */
static bool con_in_ready(uint64_t len) {
  if ((uint64_t)host_in_cnt < len) host_poll_input();
  return (uint64_t)host_in_cnt >= len || !host_input_live();
}
static void con_in_fill(Core *c, uint64_t ls, uint64_t len) {
  for (uint64_t i = 0; i < len; i++) {
    int ch = host_getc();
    c->dls[ls + i] = ch < 0 ? 0x04 : (uint8_t)ch;
  }
}

/* Network RX for a read of `len` bytes into c's D-LS: the head packet's
 * first bytes, zeros past its end; the packet leaves the queue. */
static void net_rx_fill(Core *c, uint64_t ls, uint64_t len) {
  unsigned n;
  const uint8_t *pk = net_rx_head(&n);
  for (uint64_t i = 0; i < len; i++) c->dls[ls + i] = i < n ? pk[i] : 0;
  net_rx_pop();
}

/* Completes whatever pending device reads can complete now. */
static void pend_service(void) {
  if (!npending) return;
  Core *c;
  Pending *p;
  while (host_breaks && (p = pend_oldest(DEV_CONSOLE + CON_BREAK, &c))) { host_breaks--; pend_fill(c, p, 0x0303030303030303ull); }
  while (host_ptr_ready() && (p = pend_oldest(DEV_POINTER + PTR_EVENT, &c))) pend_fill(c, p, host_ptr_pop());
  while ((p = pend_oldest(DEV_CONSOLE + CON_IN, &c)) && con_in_ready(p->len)) {
    con_in_fill(c, p->ls, p->len);
    p->on = false;
    npending--;
    slow_events++;
  }
  /* network: the oldest waiting RX read takes the next packet */
  while (net_rx_count() && (p = pend_oldest(DEV_NET + NET_RX, &c))) {
    net_rx_fill(c, p->ls, p->len);
    p->on = false;
    npending--;
    slow_events++;
  }
  if (!npending) return;
  uint64_t now = now_ticks();
  for (int i = 0; i < ncores; i++)
    for (int k = 0; k < NPEND; k++) {
      p = &cores[i].pend[k];
      if (!p->on) continue;
      if (p->port == DEV_TIMER + TMR_WAIT && now >= tmr_deadline) pend_fill(&cores[i], p, now);
      else if (p->port == DEV_FBCTL + FBC_VSYNC && now >= p->target) pend_fill(&cores[i], p, now / FB_FRAME_TICKS);
    }
}

/* One byte written to device space: byte `i` of a transfer starting at `port`. */
static void dev_write(uint64_t port, uint64_t i, uint8_t b, int from) {
  uint64_t a = port + i;
  if (port == DEV_CONSOLE) {
    if (dbg_on) dbg_con_out(b); /* the debugger's console, not its own terminal */
    else fputc(b, stdout);
    return;
  }
  if (port == DEV_CONSOLE + CON_RELEASE) {   /* complete every pending break and input read with 0 */
    Core *c;
    Pending *p;
    while ((p = pend_oldest(DEV_CONSOLE + CON_BREAK, &c))) pend_fill(c, p, 0);
    while ((p = pend_oldest(DEV_CONSOLE + CON_IN, &c))) pend_fill(c, p, 0);
    return;
  }
  if (port == DEV_POINTER + PTR_EVENT) { /* complete every waiting EVENT read with 0 */
    Core *c;
    Pending *p;
    while ((p = pend_oldest(DEV_POINTER + PTR_EVENT, &c))) pend_fill(c, p, 0);
    return;
  }
  if (a >= DEV_TIMER + TMR_DEADLINE && a < DEV_TIMER + TMR_DEADLINE + 8) {
    unsigned j = (unsigned)(a - DEV_TIMER - TMR_DEADLINE);
    tmr_wbuf = (tmr_wbuf & ~(0xffull << (8 * j))) | (uint64_t)b << (8 * j);
    if (j == 7) tmr_deadline = tmr_wbuf; /* pending waits see it at once (pend_service) */
    return;
  }
  if (port == DEV_NET + NET_TX) { net_tx_put(i, b); return; } /* the packet: sent when the transfer ends */
  if (pmap_present && a >= DEV_PMAP && a < DEV_PMAP + PMAP_WINDOW) { /* clear the bits written as 1 */
    unsigned j = (unsigned)(a & 7);
    pmap_w = (pmap_w & ~(0xffull << (8 * j))) | (uint64_t)b << (8 * j);
    if (j == 7) pmap[(a - DEV_PMAP) >> 3] &= ~pmap_w;
    return;
  }
  if (snd_present && port == DEV_SOUND + SND_PCM) { snd_pcm_byte(i, b, now_ticks()); return; } /* samples */
  if (snd_present && a >= DEV_SOUND + SND_RATE && a < DEV_SOUND + SND_RATE + 8) {
    snd_rate_byte((unsigned)(a & 7), b, now_ticks());
    return;
  }
  if (port == DEV_NET + NET_CANCEL) {        /* complete every waiting RX read with zeros */
    Core *c;
    Pending *p;
    while ((p = pend_oldest(DEV_NET + NET_RX, &c))) pend_fill(c, p, 0);
    return;
  }
  if (port == DEV_BLK0 + BLK_SQ) {
    sq_buf[sq_fill++] = b;
    if (sq_fill == 32) {
      sq_fill = 0;
      if (sq_cnt < (int)BLK_QDEPTH) {
        int slot = (sq_head + sq_cnt) % BLK_QDEPTH;
        memcpy(sq_cmds[slot], sq_buf, 32);
        sq_from[slot] = from; /* the submitting core: a buffer pairs only with it */
        sq_cnt++;
      }
      blk_run();
    }
  }
}

/* One byte read from device space: byte `i` of a transfer starting at `port`
 * (the waiting ports are handled by the caller). */
static uint8_t dev_read(uint64_t port, uint64_t i) {
  uint64_t a = port + i;
  if (a >= DEV_TIMER && a < DEV_TIMER + TMR_WINDOW) {
    unsigned j = (unsigned)(a & 7);
    switch ((a - DEV_TIMER) & ~7ull) {
    case TMR_NOW: if (j == 0) tmr_lnow = now_ticks(); return (uint8_t)(tmr_lnow >> (8 * j));
    case TMR_FREQ: return (uint8_t)((uint64_t)TMR_HZ >> (8 * j));
    case TMR_DEADLINE: if (j == 0) tmr_ldl = tmr_deadline; return (uint8_t)(tmr_ldl >> (8 * j));
    case TMR_EPOCH: return (uint8_t)(host_epoch_us >> (8 * j));
    case TMR_ZONE: return (uint8_t)((uint64_t)host_zone_s >> (8 * j));
    default: return 0; /* WAIT other than at the start of a transfer */
    }
  }
  if (a >= DEV_NET + NET_STATUS && a < DEV_NET + NET_STATUS + 8) { /* latched at byte 0 */
    unsigned j = (unsigned)(a & 7);
    if (j == 0) net_lstat = net_status();
    return (uint8_t)(net_lstat >> (8 * j));
  }
  if (a >= DEV_POINTER + PTR_STATE && a < DEV_POINTER + PTR_STATE + 8) {
    unsigned j = (unsigned)(a & 7);
    if (j == 0) ptr_lstate = host_ptr_state();
    return (uint8_t)(ptr_lstate >> (8 * j));
  }
  if (a >= DEV_PLAT && a < DEV_PLAT + plat_len) return plat_rom[a - DEV_PLAT];
  if (pmap_present && a >= DEV_PMAP && a < DEV_PMAP + PMAP_WINDOW) { /* latched at byte 0 */
    unsigned j = (unsigned)(a & 7);
    if (j == 0) pmap_l = pmap[(a - DEV_PMAP) >> 3];
    return (uint8_t)(pmap_l >> (8 * j));
  }
  if (snd_present && a >= DEV_SOUND + SND_RATE && a < DEV_SOUND + SND_WINDOW)
    return snd_read((unsigned)(a - DEV_SOUND) & ~7u, (unsigned)(a & 7), now_ticks());
  if (a >= DEV_BLK0 + BLK_IDENT && a < DEV_BLK0 + BLK_IDENT + BLK_IDENT_LEN) return blk_rom[a - DEV_BLK0];
  if (port == DEV_BLK0 + BLK_CQ) {
    if (!cq_cnt) return 0; /* an empty completion queue reads as zeros */
    uint8_t v = cq[cq_head][cq_byte++];
    if (cq_byte == 16) { cq_byte = 0; cq_head = (cq_head + 1) % BLK_QDEPTH; cq_cnt--; blk_run(); }
    return v;
  }
  return 0;
}

static void dec_invalidate(Core *c, uint64_t ls, uint64_t len); /* the fast loop's decode cache */

/* A core-control reset request (Section corectl): restart this core as if
 * just powered on, but leave the shared memories and devices alone. It is
 * taken in any mode, so a supervisor that will not yield a core can still be
 * stopped. Everything private to the core is cleared: registers, the save
 * table, the inbox, the overlay map, its device reads in flight, the CSRs.
 * Its Local Stores get the boot ROM again (the first BOOTROM_BYTES of each
 * from the boot image; the rest is cleared: the RTL keeps a boot ROM of that
 * size, not a copy of the whole image), and it resumes at the boot ROM entry
 * (pc 0) in supervisor mode with the reset capabilities, as at power-on. */
static void core_reset(Core *c) {
  int id = c->id;
  for (int k = 0; k < NPEND; k++) npending -= c->pend[k].on; /* its reads in flight are abandoned */
  memset((char *)c + offsetof(Core, halted), 0, sizeof(Core) - offsetof(Core, halted)); /* all but id */
  c->id = id;
  memcpy(c->dls, boot_dls, BOOTROM_BYTES); /* (the rest of both stores: zero, from the memset) */
  memcpy(c->ils, boot_ils, BOOTROM_BYTES);
  c->x[2] = dls_size; /* sp: the top of the D-LS, as at power-on */
  c->caps[2] = (Cap){true, SP_DEV, P_W | P_D, 0, 1, 0, 0}; /* console output: every core */
  if (id == 0) { /* core 0's reset set (a worker reset gets only the console) */
    c->caps[0] = (Cap){true, SP_T3, P_R | P_W | P_X, 0, T3_BYTES, 0, 0};
    c->caps[1] = (Cap){true, SP_T2, P_R | P_W | P_X, 0, T2_BYTES, 0, 0};
    c->caps[3] = (Cap){true, SP_DEV, P_R | P_W | P_D, 0, DEV_SPACE_LEN, 0, 0};
    c->caps[4] = (Cap){true, SP_CORE, P_W | P_D, 0, (uint64_t)ncores * 8, 0, 0};
  }
  jit_invalidate(id, 0, ils_size); /* its code changed under the JIT */
  dec_invalidate(c, 0, ils_size);
  if (dbg_on) dbg_core_reset(c);
}

static void fatal(Core *c, int cause, uint64_t tval, bool dbl) {
  if (!dbg_muted) fprintf(stderr, "core %d: %sfault %s pc=0x%llx tval=0x%llx\n", c->id, dbl ? "double " : "",
          stx_cause_name(cause), (unsigned long long)c->pc, (unsigned long long)tval);
  c->halted = true;
  faulted = true;
}

/* A trap in user mode goes to the program's own handler (utvec) when it
 * installed one and the cause is its business; halts, interrupts, privilege
 * violations and anything without a user handler go to the supervisor. */
static void win_sync(Core *c); /* the Local Store windows, below */
static void trap(Core *c, int cause, uint64_t tval) {
  if (dbg_on) dbg_trap(c, cause, tval);
  if (c->user) {
    bool to_s = cause == C_HALT || cause == C_STOP || cause == C_PRIV || cause == C_SVC || c->u_tvec == 0 ||
                c->pc == c->u_tvec;
    if (!to_s) {
      c->u_epc = c->pc;
      c->u_cause = (uint64_t)cause;
      c->u_tval = tval;
      c->pc = c->u_tvec;
      return;
    }
    c->s_epc = c->pc;
    c->s_cause = (uint64_t)cause;
    c->s_tval = tval;
    c->spp_user = true;
    c->user = false;
    win_sync(c);
    if (c->s_tvec == 0) { fatal(c, cause, tval, false); return; }
    c->pc = c->s_tvec;
    return;
  }
  bool dbl = c->s_tvec != 0 && c->pc == c->s_tvec; /* the handler's first instruction faulted */
  c->s_epc = c->pc;
  c->s_cause = (uint64_t)cause;
  c->s_tval = tval;
  c->spp_user = false;
  if (c->s_tvec == 0 || dbl) fatal(c, cause, tval, dbl);
  else c->pc = c->s_tvec;
}

static void retire(Core *c, uint64_t npc) {
  c->pc = npc;
  c->instret++;
}

static uint64_t alu(unsigned op, uint64_t a, uint64_t b) {
  switch (op) {
  case ALU_ADD: return a + b;
  case ALU_SUB: return a - b;
  case ALU_AND: return a & b;
  case ALU_OR: return a | b;
  case ALU_XOR: return a ^ b;
  case ALU_SLL: return a << (b & 63);
  case ALU_SRL: return a >> (b & 63);
  case ALU_SRA: return (uint64_t)((int64_t)a >> (b & 63));
  case ALU_SLT: return (int64_t)a < (int64_t)b;
  case ALU_SLTU: return a < b;
  case ALU_MUL: return a * b;
  case ALU_MULHU: return (uint64_t)(((unsigned __int128)a * b) >> 64);
  case ALU_DIVU: return b ? a / b : ~0ull;
  case ALU_REMU: return b ? a % b : a;
  case ALU_DIV:
    if (!b) return ~0ull;
    if (a == 0x8000000000000000ull && b == ~0ull) return a;
    return (uint64_t)((int64_t)a / (int64_t)b);
  case ALU_REM:
    if (!b) return a;
    if (a == 0x8000000000000000ull && b == ~0ull) return 0;
    return (uint64_t)((int64_t)a % (int64_t)b);
  }
  return 0;
}

/* ------------------------------------------------------------ Local Store windows */

/* A window CSR (wdata, wstack, wcode): bit 63 enables it; bits 6:0 are the
 * first virtual unit, 14:8 the number of units, 22:16 the first physical
 * unit, a unit being 1/64 of the store. In user mode, while a store has a
 * window enabled, an address must lie in one (the D-LS: wdata first, then
 * wstack), and it is relocated by that window. Supervisor mode is never
 * relocated. */
#define WIN_EN (1ull << 63)
#define WIN_BITS (WIN_EN | 0x7f7f7full)
#define WIN_BAD ((int64_t)1 << 62) /* added to an address, puts it beyond every store */
static bool win_cover(uint64_t w, uint64_t v) { return (w & WIN_EN) && v >= (w & 127) && v < (w & 127) + (w >> 8 & 127); }

/* The window (0 wdata, 1 wstack, 2 wcode) that covers unit v of a store, -1
 * for none, or -2 when that store has no window enabled. */
static int win_of(const Core *c, bool code, uint64_t v) {
  if (code) return !(c->wcsr[2] & WIN_EN) ? -2 : win_cover(c->wcsr[2], v) ? 2 : -1;
  if (!((c->wcsr[0] | c->wcsr[1]) & WIN_EN)) return -2;
  return win_cover(c->wcsr[0], v) ? 0 : win_cover(c->wcsr[1], v) ? 1 : -1;
}

/* What window w adds to an address of unit v it covers, or WIN_BAD when the
 * physical unit is beyond the store. */
static int64_t win_rel(const Core *c, int w, uint64_t v, uint64_t unit) {
  uint64_t lo = c->wcsr[w] & 127, pb = c->wcsr[w] >> 16 & 127;
  if (pb + (v - lo) >= 64) return WIN_BAD;
  return ((int64_t)pb - (int64_t)lo) * (int64_t)unit;
}

/* Brings drel/irel up to date with the mode and the window CSRs. */
static void win_sync(Core *c) {
  int want = c->user && ((c->wcsr[0] | c->wcsr[1] | c->wcsr[2]) & WIN_EN);
  if (c->wstate == want) return;
  for (uint64_t v = 0; v < 64; v++) {
    int w = want ? win_of(c, false, v) : -2;
    c->drel[v] = w == -2 ? 0 : w < 0 ? WIN_BAD : win_rel(c, w, v, dls_size / 64);
    w = want ? win_of(c, true, v) : -2;
    c->irel[v] = w == -2 ? 0 : w < 0 ? WIN_BAD : win_rel(c, w, v, ils_size / 64);
  }
  c->wstate = want;
}

/* A user-mode range of a Local Store, [*ls, *ls + len) with len > 0 and
 * the range inside the store: it must begin and end in the same window,
 * which relocates it. False if it does not. Nothing to do in supervisor
 * mode or when the store has no window. */
static bool win_range(Core *c, bool code, uint64_t *ls, uint64_t len) {
  if (!c->user || !len) return true;
  uint64_t unit = (code ? ils_size : dls_size) / 64, v0 = *ls / unit, v1 = (*ls + len - 1) / unit;
  int w0 = win_of(c, code, v0), w1 = win_of(c, code, v1);
  if (w0 == -2) return true;
  if (w0 < 0 || w0 != w1 || win_rel(c, w0, v1, unit) == WIN_BAD) return false;
  *ls += (uint64_t)win_rel(c, w0, v0, unit);
  return true;
}

/* The instruction at c's pc, fetched as step() does (a user pc relocated by
 * the code window): false if the fetch faults. */
static bool fetch_ir(const Core *c, uint32_t *ir) {
  if (c->pc & 3 || c->pc >= ils_size) return false;
  uint64_t ipa = c->pc + (uint64_t)c->irel[c->pc / (ils_size / 64)];
  if (ipa >= ils_size) return false;
  memcpy(ir, c->ils + ipa, 4);
  return true;
}

/* ------------------------------------------------------------ one instruction */

/* The tags of c's in-flight (pending) device reads. */
static uint64_t tag_busy(const Core *c) {
  uint64_t m = 0;
  for (int i = 0; i < NPEND; i++)
    if (c->pend[i].on) m |= 1ull << c->pend[i].tag;
  return m;
}

static void dec_invalidate(Core *c, uint64_t ls, uint64_t len); /* the fast loop's decode cache, below */

/* A far load or store (tgeom.FA set, addr at or past the D-LS): looks addr
 * up in the tag table as ltag does. A hit gives the D-LS address of the
 * bytes in *pa (relocated by the windows) and, for a store, marks the way
 * dirty in the set's counter word. Returns 0 on a hit, 1 if it trapped
 * (lsfault for a bad table or line, dmiss for a line that is not there),
 * -1 if the table is still arriving from a device read (wait). */
static int far_ls(Core *c, uint64_t addr, uint64_t sz, bool store, uint64_t *pa) {
  unsigned lsh = c->tgeom & 63, lsets = (c->tgeom >> 6) & 63, ways = (c->tgeom >> 12) & 15;
  uint64_t line = addr >> lsh, set = line & ((1ull << lsets) - 1), span = ((uint64_t)ways + 1) * 8;
  uint64_t eb = c->ttag + set * span, key = line << 1 | 1;
  if (!ways || (eb & 7) || eb > dls_size - span) { trap(c, C_LSFAULT, eb); return 1; }
  if (lsh < 3) { trap(c, C_LSFAULT, addr); return 1; } /* a line must hold any aligned scalar */
  uint64_t veb = eb;
  if (!win_range(c, false, &eb, span)) { trap(c, C_LSFAULT, veb); return 1; }
  for (int i = 0; i < NPEND; i++)
    if (c->pend[i].on && eb < c->pend[i].ls + c->pend[i].len && c->pend[i].ls < eb + span) {
      if (c->ccr & 1) { trap(c, C_PEND, veb); return 1; }
      return -1;
    }
  unsigned w = 0;
  while (w < ways && rd64(c->dls + eb + 8ull * w) != key) w++;
  if (w == ways) { trap(c, C_DMISS, addr); return 1; }
  uint64_t da = c->tdata + ((set * ways + w) << lsh) + (addr & ((1ull << lsh) - 1));
  if ((da & (sz - 1)) || da > dls_size - sz) { trap(c, C_LSFAULT, addr); return 1; } /* (tdata misaligned) */
  uint64_t p = da + (uint64_t)c->drel[da / (dls_size / 64)];
  if (p >= dls_size) { trap(c, C_LSFAULT, addr); return 1; }
  for (int i = 0; i < NPEND; i++)
    if (c->pend[i].on && p < c->pend[i].ls + c->pend[i].len && c->pend[i].ls < p + sz) {
      if (c->ccr & 1) { trap(c, C_PEND, addr); return 1; }
      return -1;
    }
  if (store) {
    uint64_t ctr = rd64(c->dls + eb + 8ull * ways);
    if (!(ctr >> (32 + w) & 1)) wr64(c->dls + eb + 8ull * ways, ctr | 1ull << (32 + w));
  }
  *pa = p;
  return 0;
}

/* Executes one instruction. Returns false if the core is blocked (nothing happened). */
static bool step(Core *c) {
  if (c->user && c->ipend) { c->ipend = false; trap(c, C_STOP, 0); return true; }
#ifdef STRATA_LSSTATS
  if (c->user) lss_user(c);
#endif
  if (c->pc & 3 || c->pc >= ils_size) { trap(c, C_IFAULT, c->pc); return true; }
  uint64_t ipa = c->pc + (uint64_t)c->irel[c->pc / (ils_size / 64)]; /* (a window relocates the fetch) */
  if (ipa >= ils_size) { trap(c, C_IFAULT, c->pc); return true; }
  uint32_t ir;
  memcpy(&ir, c->ils + ipa, 4);
  if (trace && !c->traced) fprintf(trace, "%d %08llx %08x\n", c->id, (unsigned long long)c->pc, ir);
  c->traced = true;

  unsigned op = ir >> 26, rd = (ir >> 21) & 31, rs1 = (ir >> 16) & 31, rs2 = (ir >> 11) & 31;
  unsigned funct = ir & 0x7ff, imm16 = ir & 0xffff;
  uint64_t simm = (uint64_t)sext(imm16, 16), zimm = imm16;
  uint64_t a = c->x[rs1], b = c->x[rs2];
  uint64_t npc = c->pc + 4;

  switch (op) {
  case OP_ALU:
    if (funct >> 4) { trap(c, C_ILLEGAL, ir); return true; }
    setx(c, rd, alu(funct & 15, a, b));
    break;
  case OP_ADDI: setx(c, rd, a + simm); break;
  case OP_SLTI: setx(c, rd, (int64_t)a < (int64_t)simm); break;
  case OP_SLTIU: setx(c, rd, a < simm); break;
  case OP_ANDI: setx(c, rd, a & zimm); break;
  case OP_ORI: setx(c, rd, a | zimm); break;
  case OP_XORI: setx(c, rd, a ^ zimm); break;
  case OP_SLLI: setx(c, rd, a << (imm16 & 63)); break;
  case OP_SRLI: setx(c, rd, a >> (imm16 & 63)); break;
  case OP_SRAI: setx(c, rd, (uint64_t)((int64_t)a >> (imm16 & 63))); break;
  case OP_LUI: setx(c, rd, simm << 16); break;

  case OP_LD: case OP_LW: case OP_LWU: case OP_LH: case OP_LHU: case OP_LB: case OP_LBU:
  case OP_SD: case OP_SW: case OP_SH: case OP_SB: {
    bool store = op >= OP_SD;
    int lg = store ? 3 - (int)(op - OP_SD)
                   : op == OP_LD ? 3 : op <= OP_LWU ? 2 : op <= OP_LHU ? 1 : 0;
    uint64_t sz = 1ull << lg;
    uint64_t base = store ? c->x[rs1] : a;
    uint64_t addr = base + simm, pa;
    if (addr & (sz - 1)) { trap(c, C_LSFAULT, addr); return true; }
    if (addr >= dls_size && (c->tgeom >> 16 & 1)) {
      /* tgeom.FA: a far load or store, through the tag table (the software
       * cache's lines in the D-LS): a hit reaches the line, a miss traps */
      int r = far_ls(c, addr, sz, store, &pa);
      if (r < 0) return false; /* the table is still arriving */
      if (r > 0) return true;  /* trapped */
    } else {
      if (addr > dls_size - sz) { trap(c, C_LSFAULT, addr); return true; }
      pa = addr + (uint64_t)c->drel[addr / (dls_size / 64)]; /* (relocated by its window) */
      if (pa >= dls_size) { trap(c, C_LSFAULT, addr); return true; }
    }
    for (int i = 0; i < NPEND; i++)
      if (c->pend[i].on && pa < c->pend[i].ls + c->pend[i].len && c->pend[i].ls < pa + sz) {
        if (c->ccr & 1) { trap(c, C_PEND, addr); return true; } /* CCR.PTRAP: trap instead of waiting */
        return false; /* the bytes are still in flight */
      }
    if (store) {
      uint64_t v = c->x[rd];
      memcpy(c->dls + pa, &v, sz);
#ifdef STRATA_LSSTATS
      lss_store(c, pa, sz);
#endif
    } else {
      uint64_t v = 0;
      memcpy(&v, c->dls + pa, sz);
#ifdef STRATA_LSSTATS
      lss_load(c, pa, sz);
#endif
      bool sgn = op == OP_LW || op == OP_LH || op == OP_LB;
      if (sgn && lg < 3) v = (uint64_t)sext(v, 8 << lg);
      setx(c, rd, v);
    }
    break;
  }

  case OP_BEQ: case OP_BNE: case OP_BLT: case OP_BGE: case OP_BLTU: case OP_BGEU: {
    uint64_t x1 = c->x[rd], x2 = c->x[rs1];
    bool t = false;
    switch (op) {
    case OP_BEQ: t = x1 == x2; break;
    case OP_BNE: t = x1 != x2; break;
    case OP_BLT: t = (int64_t)x1 < (int64_t)x2; break;
    case OP_BGE: t = (int64_t)x1 >= (int64_t)x2; break;
    case OP_BLTU: t = x1 < x2; break;
    case OP_BGEU: t = x1 >= x2; break;
    }
    if (t) npc = c->pc + (simm << 2);
    break;
  }
  case OP_JAL:
    setx(c, rd, c->pc + 4);
    npc = c->pc + ((uint64_t)sext(ir & 0x1fffff, 21) << 2);
    break;
  case OP_JALR:
    npc = (a + simm) & ~3ull;
    setx(c, rd, c->pc + 4);
    break;

  case OP_XFER: {
    unsigned sub = (ir >> 23) & 7, rl = (ir >> 14) & 31, ci = (ir >> 10) & 15, ro = (ir >> 5) & 31,
             rn = ir & 31;
    if (sub > XF_GETX) { trap(c, C_ILLEGAL, ir); return true; }
    Cap *k = &c->caps[ci];
    uint64_t ls = c->x[rl], off = c->x[ro], len = c->x[rn];
    uint8_t need = sub == XF_GET ? P_R : sub == XF_PUT ? P_W : P_X;
    uint64_t limit = sub == XF_GETX ? ils_size : dls_size;
    int f = 0;
    if (!live(*k)) f = C_CAPINV;
    else if (!(k->perms & need)) f = C_PERM;
    else if (k->space == SP_EP) f = C_PERM;
    else if ((k->space == SP_DEV || k->space == SP_CORE) && sub == XF_GETX) f = C_PERM;
    else if (k->space == SP_CORE && sub != XF_PUT) f = C_PERM;
    else if (k->space != SP_DEV && ((ls | off | len) & 7)) f = C_XALIGN;
    else if (k->space == SP_DEV ? off >= k->len /* a device offset names a port */
                                : (off > k->len || len > k->len - off)) f = C_BOUNDS;
    else if (ls > limit || len > limit - ls) f = C_LSFAULT;
    uint64_t vls = ls; /* (the issuer's own address: what the overlay map holds) */
    if (!f && !win_range(c, sub == XF_GETX, &ls, len)) f = C_LSFAULT;
    if (f) { trap(c, f, f == C_LSFAULT ? vls : off); return true; }
    /* a transfer whose D-LS bytes overlap an in-flight device read waits for
     * it (it is ordered after the read), as loads and stores do */
    if (sub != XF_GETX && len)
      for (int i = 0; i < NPEND; i++)
        if (c->pend[i].on && ls < c->pend[i].ls + c->pend[i].len && c->pend[i].ls < ls + len) {
          if (c->ccr & 1) { trap(c, C_PEND, vls); return true; } /* CCR.PTRAP: trap instead of waiting */
          return false;
        }
    unsigned tg = (ir >> 19) & 15;
    if (tag_busy(c) >> tg & 1) return false; /* the tag is still in flight: the issue waits */
    uint64_t far = k->base + off;
#ifdef STRATA_LSSTATS
    if (k->space != SP_CORE) lss_xfer(c, sub, ls, far, len);
#endif
    if (k->space != SP_CORE)
      bus_count(c->id, c->user, c->pc, c->x[1], sub == XF_GET ? BS_GET : sub == XF_PUT ? BS_PUT : BS_GETX, k->space, far, len, k->len);
    if (sub == XF_GETX) { /* code being replaced: forget overlay mappings that point into it */
      jit_invalidate(c->id, ls, len); /* and its translations */
      dec_invalidate(c, ls, len);
      uint64_t sl = c->xslot ? 1ull << c->xslot : 4;
      for (int i = 0; i < NXMAP; i++)
        if (c->xm_v[i] && c->xm_ils[i] < vls + len && vls < c->xm_ils[i] + sl) c->xm_v[i] = false;
    }
    if (k->space == SP_CORE) { /* core control: bit 0 = stop request, bit 1 = reset request */
      for (uint64_t i = 0; i < len; i += 8) {
        uint64_t n = (far + i) / 8, w = rd64(c->dls + ls + i);
        if (n >= (uint64_t)ncores) continue;
        if (w & 1) cores[n].ipend = true;
        if (w & 2) { /* reset request: taken in any mode, even when halted */
          if ((int)n == c->id) { cores[n].reset_req = true; cores[n].halted = false; } /* self: at the next boundary */
          else core_reset(&cores[n]); /* another core: now, so a following gift reaches the reset core */
        }
      }
    } else if (k->space == SP_DEV && sub == XF_GET && len &&
               (far == DEV_CONSOLE + CON_IN || far == DEV_CONSOLE + CON_BREAK ||
                far == DEV_TIMER + TMR_WAIT || far == DEV_FBCTL + FBC_VSYNC || far == DEV_POINTER + PTR_EVENT ||
                far == DEV_NET + NET_RX)) {
      /* a read that may have to wait: it completes now if it can, else stays in flight */
      Pending p = {true, (int)tg, ls, len, far, 0, pend_seq++};
      uint64_t now = 0;
      if (far == DEV_CONSOLE + CON_IN) fflush(stdout);
      if (far == DEV_TIMER + TMR_WAIT || far == DEV_FBCTL + FBC_VSYNC) now = now_ticks();
      if (far == DEV_FBCTL + FBC_VSYNC) p.target = (now / FB_FRAME_TICKS + 1) * FB_FRAME_TICKS;
      bool ready = far == DEV_CONSOLE + CON_IN ? con_in_ready(len)
                 : far == DEV_NET + NET_RX ? net_rx_count() > 0
                 : far == DEV_CONSOLE + CON_BREAK ? host_breaks > 0
                 : far == DEV_POINTER + PTR_EVENT ? host_ptr_ready()
                 : far == DEV_TIMER + TMR_WAIT ? now >= tmr_deadline : false;
      int slot = -1;
      for (int i = 0; i < NPEND && slot < 0; i++)
        if (!c->pend[i].on) slot = i;
      if (!ready && slot < 0) return false; /* too many in flight: the issue waits */
      if (ready) {
        if (far == DEV_CONSOLE + CON_IN) con_in_fill(c, ls, len);
        else if (far == DEV_NET + NET_RX) net_rx_fill(c, ls, len);
        else {
          if (far == DEV_CONSOLE + CON_BREAK) host_breaks--;
          uint64_t v = far == DEV_CONSOLE + CON_BREAK ? 0x0303030303030303ull
                     : far == DEV_POINTER + PTR_EVENT ? host_ptr_pop() : now;
          for (uint64_t i = 0; i < len; i++) c->dls[ls + i] = i < 8 ? (uint8_t)(v >> (8 * i)) : 0;
        }
      } else {
        c->pend[slot] = p;
        npending++;
      }
    } else if (k->space == SP_DEV) {
      for (uint64_t i = 0; i < len; i++) {
        if (sub == XF_PUT) dev_write(far, i, c->dls[ls + i], c->id);
        else c->dls[ls + i] = dev_read(far, i);
      }
      if (sub == XF_PUT && far == DEV_FBCTL + FBC_PRESENT && len) host_present(t3 + FB_BASE);
      if (sub == XF_PUT && far == DEV_NET + NET_TX && len) net_tx_done(len); /* one transfer, one packet */
      if (sub == XF_PUT && far == DEV_SOUND + SND_PCM) snd_flush(); /* its samples go to the host */
      fflush(stdout);
    } else {
      for (uint64_t i = 0; i < len; i += 8) {
        uint8_t *fp = far_ptr(k->space, far + i);
        if (sub == XF_PUT) { memcpy(fp, c->dls + ls + i, 8); far_wrote(k->space, far + i); }
        else memcpy((sub == XF_GET ? c->dls : c->ils) + ls + i, fp, 8);
      }
    }
    break;
  }
  /* memory transfers complete at once; only a pending device read keeps a tag busy */
  case OP_TWAIT:
    if (tag_busy(c) & imm16) return false;
    break;
  case OP_TPOLL: setx(c, rd, tag_busy(c) & imm16); break;
  case OP_TANY: { /* wait until any selected source is ready: tags 0-15 idle, bit 16 a gift */
    uint64_t want = a & 0x1ffff, ready = want & 0xffff & ~tag_busy(c);
    if ((want >> 16 & 1) && c->user) { trap(c, C_PRIV, ir); return true; } /* the inbox is the kernel's */
    if (want >> 16 & 1)
      for (int i = 0; i <= ncores; i++)
        if (c->iq_cnt[i]) ready |= 1ull << 16;
    if (want && !ready) return false;
    setx(c, rd, ready);
    break;
  }
  case OP_TAMO: {
    unsigned ci = (funct >> 7) & 15, aop = funct & 7;
    if (aop > AMO_OR || ((funct >> 3) & 15)) { trap(c, C_ILLEGAL, ir); return true; }
    Cap *k = &c->caps[ci];
    int f = 0;
    if (!live(*k)) f = C_CAPINV;
    else if (!(k->perms & P_A)) f = C_PERM;
    else if (a & 7) f = C_XALIGN;
    else if (k->len < 8 || a > k->len - 8) f = C_BOUNDS;
    if (f) { trap(c, f, a); return true; }
    bus_count(c->id, c->user, c->pc, c->x[1], BS_AMO, k->space, k->base + a, 8, k->len);
    uint8_t *fp = far_ptr(k->space, k->base + a);
    uint64_t old = fp ? rd64(fp) : 0, nw = old;
    switch (aop) {
    case AMO_ADD: nw = old + b; break;
    case AMO_SWAP: nw = b; break;
    case AMO_CAS: nw = old == c->x[rd] ? b : old; break;
    case AMO_AND: nw = old & b; break;
    case AMO_OR: nw = old | b; break;
    }
    if (fp) { wr64(fp, nw); far_wrote(k->space, k->base + a); }
    setx(c, rd, old);
    break;
  }

  case OP_CAP: {
    unsigned fn = funct & 15, slot = (funct >> 5) & 63, cd = rd & 15, cs = rs1 & 15;
    bool cap_rd = fn == CF_MOV || fn == CF_SPLIT || fn == CF_JOIN || fn == CF_SHARE || fn == CF_ATOM ||
                  fn == CF_RESTR || fn == CF_TAKE || fn == CF_CLEAR || fn == CF_RESTORE;
    /* a destination may be overwritten only if it is empty or copyable */
#define DEST_OK(k) (!live(k) || ((k).perms & P_D))
    bool cap_rs = fn == CF_MOV || fn == CF_SPLIT || fn == CF_JOIN || fn == CF_SHARE || fn == CF_ATOM ||
                  fn == CF_RESTR || fn == CF_BASE || fn == CF_LEN || fn == CF_PERMS || fn == CF_VALID ||
                  fn == CF_GIVE || fn == CF_SAVE;
    if (fn > CF_POLL || (cap_rd && (rd & 16)) || (cap_rs && (rs1 & 16))) { trap(c, C_ILLEGAL, ir); return true; }
    Cap s = c->caps[cs], dcap = c->caps[cd];
    bool linear = !(s.perms & P_D);
    switch (fn) {
    case CF_MOV: case CF_RESTR:
      if (!live(s)) { trap(c, C_CAPINV, cs); return true; }
      if (cd != cs && !DEST_OK(dcap)) { trap(c, C_CAPOP, cd); return true; }
      if (fn == CF_RESTR) s.perms &= (uint8_t)(b & 63);
      c->caps[cd] = s;
      if (cd != cs && linear) c->caps[cs] = (Cap){0};
      break;
    case CF_SPLIT:
      if (!live(s)) { trap(c, C_CAPINV, cs); return true; }
      /* capabilities are 8-byte aligned: the split point must be a multiple of 8 */
      /* a revoker is cut only at granule boundaries */
      if (cd == cs || b > s.len || (b & 7) || ((s.perms & P_V) && (b & GMASK)) || !DEST_OK(dcap)) {
        trap(c, C_CAPOP, b);
        return true;
      }
      c->caps[cd] = (Cap){true, s.space, s.perms, s.base + b, s.len - b, s.rv, s.gen};
      c->caps[cs].len = b;
      break;
    case CF_JOIN:
      if (!live(s) || !live(dcap)) { trap(c, C_CAPINV, cs); return true; }
      /* never across units: revocable pieces join only with the same generation,
       * and not where a unit begins (cs's base on a HEAD granule boundary) */
      if (cd == cs || dcap.space != s.space || dcap.perms != s.perms || dcap.rv != s.rv || dcap.gen != s.gen ||
          dcap.base + dcap.len != s.base || (s.rv && !(s.base & GMASK) && ghead[gidx(s.space, s.base)])) {
        trap(c, C_CAPOP, cs);
        return true;
      }
      c->caps[cd].len += s.len;
      c->caps[cs] = (Cap){0};
      break;
    case CF_SHARE:
      if (!live(s)) { trap(c, C_CAPINV, cs); return true; }
      if (!(s.perms & (P_R | P_X))) { trap(c, C_PERM, cs); return true; }
      if (cd != cs && !DEST_OK(dcap)) { trap(c, C_CAPOP, cd); return true; }
      c->caps[cd] = (Cap){true, s.space, (uint8_t)((s.perms & (P_R | P_X)) | P_D), s.base, s.len, s.rv, s.gen};
      if (cd != cs && linear) c->caps[cs] = (Cap){0};
      break;
    case CF_ATOM:
      if (!live(s)) { trap(c, C_CAPINV, cs); return true; }
      if (!(s.perms & P_W) || (s.space != SP_T2 && s.space != SP_T3)) { trap(c, C_PERM, cs); return true; }
      if (cd != cs && !DEST_OK(dcap)) { trap(c, C_CAPOP, cd); return true; }
      c->caps[cd] = (Cap){true, s.space, P_A | P_D, s.base, s.len, s.rv, s.gen};
      if (cd != cs) c->caps[cs] = (Cap){0};
      break;
    case CF_BASE: case CF_LEN: case CF_PERMS:
      if (!live(s)) { trap(c, C_CAPINV, cs); return true; }
      setx(c, rd, fn == CF_BASE ? s.base : fn == CF_LEN ? s.len : (uint64_t)s.space << 8 | s.perms);
      break;
    case CF_VALID: setx(c, rd, live(s)); break;
    case CF_GIVE: {
      if (!live(s)) { trap(c, C_CAPINV, cs); return true; }
      if ((c->user && !c->corecount) || (c->corecount && b >= c->corecount)) { trap(c, C_CAPOP, b); return true; } /* outside the window */
      b += c->corebase;
      if (b > (uint64_t)ncores || (b < (uint64_t)ncores && cores[b].halted)) { trap(c, C_CAPOP, b); return true; }
      if (b == (uint64_t)ncores) { /* node ncores is block device 0 */
        if (bi_cnt == IQ) return false;
        blk_inbox[(bi_head + bi_cnt) % IQ] = (Gift){s, c->id};
        bi_cnt++;
      } else if (!inbox_push(&cores[b], s, c->id)) {
        return false;
      }
      if (linear) c->caps[cs] = (Cap){0};
      if (b == (uint64_t)ncores) blk_run();
      break;
    }
    case CF_TAKE: {
      if (c->user) { trap(c, C_PRIV, ir); return true; } /* user mode: the inbox is the kernel's (it emulates ctake) */
      if (!DEST_OK(dcap)) { trap(c, C_CAPOP, cd); return true; }
      /* from a named sender, or else the lowest-numbered sender that has one */
      int from = -1;
      if (funct & 16) {
        uint64_t n = b + c->corebase;
        if (n < (uint64_t)MAXNODES && c->iq_cnt[n]) from = (int)n;
      } else {
        for (int i = 0; i <= ncores && from < 0; i++)
          if (c->iq_cnt[i]) from = i;
      }
      if (from < 0) return false;
      c->caps[cd] = c->inbox[from][0];
      for (int i = 1; i < c->iq_cnt[from]; i++) c->inbox[from][i - 1] = c->inbox[from][i];
      c->iq_cnt[from]--;
      c->takefrom = (uint64_t)from - c->corebase;
      break;
    }
    case CF_POLL: {
      if (c->user) { trap(c, C_PRIV, ir); return true; }
      uint64_t m = 0;
      for (int i = 0; i <= ncores; i++) {
        uint64_t f = (uint64_t)i - c->corebase;
        if (c->iq_cnt[i] && f < 64) m |= 1ull << f;
      }
      setx(c, rd, m);
      break;
    }
    case CF_CLEAR: c->caps[cd] = (Cap){0}; break;
    case CF_SAVE:
      if (c->user) { trap(c, C_PRIV, ir); return true; } /* the save table belongs to the supervisor */
      if (!live(s)) { trap(c, C_CAPINV, cs); return true; }
      if (!DEST_OK(c->ctab[slot])) { trap(c, C_CAPOP, slot); return true; }
      c->ctab[slot] = s;
      if (linear) c->caps[cs] = (Cap){0};
      break;
    case CF_RESTORE:
      if (c->user) { trap(c, C_PRIV, ir); return true; }
      if (!live(c->ctab[slot])) { trap(c, C_CAPINV, slot); return true; }
      if (!DEST_OK(dcap)) { trap(c, C_CAPOP, cd); return true; }
      c->caps[cd] = c->ctab[slot];
      if (!(c->ctab[slot].perms & P_D)) c->ctab[slot] = (Cap){0};
      break;
    }
    break;
  }

  case OP_CSRR: {
    uint64_t v = 0;
    switch (imm16) {
    case CSR_CYCLE: v = c->instret; break; /* the emulator's clock is its instruction count */
    case CSR_INSTRET: v = c->instret; break;
    case CSR_CAUSE: v = c->user ? c->u_cause : c->s_cause; break; /* banked by mode */
    case CSR_EPC: v = c->user ? c->u_epc : c->s_epc; break;
    case CSR_TVAL: v = c->user ? c->u_tval : c->s_tval; break;
    case CSR_TVEC: v = c->user ? c->u_tvec : c->s_tvec; break;
    case CSR_CCR: v = c->ccr; break;
    case CSR_COREID: v = (uint64_t)c->id - c->corebase; break;
    case CSR_TTAG: v = c->ttag; break;
    case CSR_TDATA: v = c->tdata; break;
    case CSR_TGEOM: v = c->tgeom; break;
    case CSR_NCORES: v = c->corecount ? c->corecount : (uint64_t)ncores; break;
    case CSR_SCRATCH: v = c->scratch; break;
    case CSR_STALLS: v = 0; break;
    case CSR_TAKEFROM: v = c->takefrom; break;
    case CSR_COREBASE: v = c->corebase; break;
    case CSR_CORECOUNT: v = c->corecount; break;
    case CSR_STATUS: v = (c->user ? 0 : 1) | (c->spp_user ? 0 : 2); break;
    case CSR_UCAUSE: v = c->u_cause; break;
    case CSR_UEPC: v = c->u_epc; break;
    case CSR_UTVAL: v = c->u_tval; break;
    case CSR_UTVEC: v = c->u_tvec; break;
    case CSR_XSLOT: v = c->xslot; break;
    case CSR_SSCRATCH: case CSR_IPEND: case CSR_WDATA: case CSR_WSTACK: case CSR_WCODE:
      if (c->user) { trap(c, C_PRIV, ir); return true; }
      v = imm16 == CSR_SSCRATCH ? c->sscratch : imm16 == CSR_IPEND ? c->ipend : c->wcsr[imm16 - CSR_WDATA];
      break;
    }
    setx(c, rd, v);
    break;
  }
  case OP_CSRW:
    if (c->user && (imm16 == CSR_STATUS || imm16 == CSR_COREBASE || imm16 == CSR_CORECOUNT ||
                    (imm16 >= CSR_UCAUSE && imm16 <= CSR_IPEND) || (imm16 >= CSR_WDATA && imm16 <= CSR_WCODE))) {
      trap(c, C_PRIV, ir); /* supervisor state */
      return true;
    }
    switch (imm16) {
    case CSR_CAUSE: if (c->user) c->u_cause = a; else c->s_cause = a; break;
    case CSR_EPC: if (c->user) c->u_epc = a; else c->s_epc = a; break;
    case CSR_TVAL: if (c->user) c->u_tval = a; else c->s_tval = a; break;
    case CSR_TVEC: if (c->user) c->u_tvec = a; else c->s_tvec = a; break;
    case CSR_CCR: c->ccr = a; break;
    case CSR_TTAG: c->ttag = a; break;
    case CSR_TDATA: c->tdata = a; break;
    case CSR_TGEOM: c->tgeom = a; break;
    case CSR_SCRATCH: c->scratch = a; break;
    case CSR_COREBASE: c->corebase = a; break;
    case CSR_CORECOUNT: c->corecount = a; break;
    case CSR_STATUS: c->spp_user = !(a & 2); break; /* bit 1: eret returns to supervisor */
    case CSR_UCAUSE: c->u_cause = a; break;
    case CSR_UEPC: c->u_epc = a; break;
    case CSR_UTVAL: c->u_tval = a; break;
    case CSR_UTVEC: c->u_tvec = a; break;
    case CSR_SSCRATCH: c->sscratch = a; break;
    case CSR_IPEND: c->ipend = a & 1; break;
    case CSR_XSLOT: c->xslot = a & 63; break;
    case CSR_WDATA: case CSR_WSTACK: case CSR_WCODE:
      c->wcsr[imm16 - CSR_WDATA] = a & WIN_BITS;
      c->wstate = 2; /* (supervisor mode: the user's view is made at the next eret) */
      win_sync(c);
      break;
    }
    break;

  case OP_SYS:
    if (imm16 == SYS_HALT && tag_busy(c)) return false; /* halt drains the core's transfers first */
    if (imm16 == SYS_HALT && c->user) { trap(c, C_HALT, 0); return true; } /* back to the supervisor */
    if (imm16 == SYS_HALT) {
      c->instret++;
      c->halted = true;
      if (!dbg_muted) fprintf(stderr, "core %d: halt a0=%lld instret=%llu\n", c->id, (long long)c->x[10],
              (unsigned long long)c->instret);
      return true;
    }
    if (imm16 == SYS_SVC) { trap(c, c->user ? C_SVC : C_ILLEGAL, c->user ? 0 : ir); return true; }
    if (imm16 == SYS_ERET) {
      if (c->user) { npc = c->u_epc; break; }
      npc = c->s_epc;
      c->user = c->spp_user;
      win_sync(c);
      break;
    }
    trap(c, C_ILLEGAL, ir);
    return true;

  case OP_LTAG: case OP_LINST: {
    unsigned lsh = c->tgeom & 63, lsets = (c->tgeom >> 6) & 63, ways = (c->tgeom >> 12) & 15;
    uint64_t line = a >> lsh, set = line & ((1ull << lsets) - 1), span = ((uint64_t)ways + 1) * 8;
    uint64_t eb = c->ttag + set * span, key = line << 1 | 1;
    if (!ways || (eb & 7) || eb > dls_size - span) { trap(c, C_LSFAULT, eb); return true; }
    uint64_t veb = eb; /* (the table, relocated by its window) */
    if (!win_range(c, false, &eb, span)) { trap(c, C_LSFAULT, veb); return true; }
    for (int i = 0; i < NPEND; i++) /* the set's entry overlaps an in-flight device read: wait (or pend) */
      if (c->pend[i].on && eb < c->pend[i].ls + c->pend[i].len && c->pend[i].ls < eb + span) {
        if (c->ccr & 1) { trap(c, C_PEND, veb); return true; }
        return false;
      }
    /* the set's counter word: the replacement index in bits 3:0, way w's
     * dirty bit (set by far stores) in bit 32 + w */
    uint64_t ctr = rd64(c->dls + eb + 8ull * ways), victim = (ctr & 15) < ways ? ctr & 15 : 0;
    if (op == OP_LTAG) {
      uint64_t res = c->tdata + ((set * ways + victim) << lsh) | 0x8000000000000000ull |
                     (ctr >> (32 + victim) & 1) << 62; /* (bit 62: the victim is dirty) */
      for (unsigned w = 0; w < ways; w++)
        if (rd64(c->dls + eb + 8ull * w) == key) {
          res = c->tdata + ((set * ways + w) << lsh) + (a & ((1ull << lsh) - 1));
          break;
        }
      setx(c, rd, res);
    } else {
#ifdef STRATA_LSSTATS
      lss_store(c, eb, 8ull * ways + 8);
#endif
      wr64(c->dls + eb + 8 * victim, key);
      uint64_t dirty = ctr & 0x7fff00000000ull & ~(1ull << (32 + victim)); /* the victim's goes */
      wr64(c->dls + eb + 8ull * ways, dirty | (victim + 1 == ways ? 0 : victim + 1));
    }
    break;
  }

  case OP_XMAP: {
    unsigned idx = rd, ci = funct & 15;
    if (rd >= nxmap) { trap(c, C_ILLEGAL, ir); return true; }
    if (funct & 16) { c->xm_v[idx] = false; break; }
    Cap *k = &c->caps[ci];
    if (!live(*k)) { trap(c, C_CAPINV, ci); return true; }
    if (!(k->perms & P_X)) { trap(c, C_PERM, ci); return true; }
    if (b >= k->len) { trap(c, C_BOUNDS, b); return true; }
    /* with xslot = n the far address must start a 2^n-byte slot */
    if (c->xslot && ((k->base + b) & ((1ull << c->xslot) - 1))) { trap(c, C_XALIGN, b); return true; }
    uint64_t pa = a; /* (in user mode, inside its code window: the map keeps the address it was given) */
    if ((a & 3) || a >= ils_size || !win_range(c, true, &pa, 4)) { trap(c, C_LSFAULT, a); return true; }
    c->xm_v[idx] = true;
    c->xm_sp[idx] = k->space;
    c->xm_far[idx] = k->base + b;
    c->xm_ils[idx] = a;
    break;
  }
  case OP_XCALL: {
    /* With xslot = 0 a map entry matches one far address exactly. With
     * xslot = n it covers the 2^n-byte slot holding its far address (xmap
     * made it a multiple of 2^n; the low bits of an entry made under a
     * smaller xslot are ignored): any far address in the slot hits, at the
     * same offset in the I-LS slot. A call made from inside a mapped unit
     * links to a far return address (bit 63 set) that xret resolves later,
     * so the caller may be evicted meanwhile. */
    unsigned sh = (unsigned)c->xslot;
    uint64_t lo = (1ull << sh) - 1; /* the offset in a slot */
    uint64_t key;
    if (funct & 16) { /* xret rs1 */
      if (!(a >> 63)) { npc = a & ~3ull; break; }
      key = a & ~(1ull << 63);
      int hit = -1;
      for (int i = 0; i < NXMAP && hit < 0; i++)
        if (c->xm_v[i] && key >> sh == c->xm_far[i] >> sh) hit = i;
      if (hit < 0) { trap(c, C_XMISS, a); return true; }
      npc = c->xm_ils[hit] + (key & lo);
      break;
    }
    unsigned ci = funct & 15;
    Cap *k = &c->caps[ci];
    if (!live(*k)) { trap(c, C_CAPINV, ci); return true; }
    if (!(k->perms & P_X)) { trap(c, C_PERM, ci); return true; }
    if (a >= k->len) { trap(c, C_BOUNDS, a); return true; }
    key = k->base + a;
    int hit = -1;
    for (int i = 0; i < NXMAP && hit < 0; i++)
      if (c->xm_v[i] && c->xm_sp[i] == k->space && key >> sh == c->xm_far[i] >> sh) hit = i;
    if (hit < 0) { trap(c, C_XMISS, key); return true; }
    uint64_t link = c->pc + 4;
    if (c->xslot)
      for (int i = 0; i < NXMAP; i++)
        if (c->xm_v[i] && c->pc >= c->xm_ils[i] && c->pc - c->xm_ils[i] <= lo) {
          link = (1ull << 63) | ((c->xm_far[i] & ~lo) + (c->pc + 4 - c->xm_ils[i]));
          break;
        }
    setx(c, rd, link);
    npc = c->xm_ils[hit] + (key & lo);
    break;
  }

  case OP_CAP2: {
    unsigned fn = funct & 15, cd = rd & 15, cs = rs1 & 15;
    if ((rd | rs1) & 16 || fn > C2_RESTOREX) { trap(c, C_ILLEGAL, ir); return true; }
    if (c->user && fn != C2_SEND && fn != C2_RECV) { trap(c, C_PRIV, ir); return true; }
    Cap s = c->caps[cs], dcap = c->caps[cd];
    switch (fn) {
    case C2_DOM: { /* make a region revocable: cd = working capability, cs becomes its revoker */
      if (!live(s)) { trap(c, C_CAPINV, cs); return true; }
      if (cd == cs || !(s.perms & P_W) || (s.perms & P_D) || s.rv || (s.space != SP_T2 && s.space != SP_T3) ||
          !s.len || ((s.base | s.len) & GMASK) || !DEST_OK(dcap)) { trap(c, C_CAPOP, cs); return true; }
      int a = gidx(s.space, s.base), n = (int)(s.len >> GRAN_SHIFT), end = s.space == SP_T3 ? (int)NGRAN3 : (int)(NGRAN3 + NGRAN2);
      uint16_t m = 0;
      for (int k = a; k < a + n; k++)
        if (ggen[k] > m) m = ggen[k];
      m++; /* one generation for the whole region, newer than any of its granules had */
      for (int k = a; k < a + n; k++) {
        ggen[k] = m;
        ghead[k] = k == a;
      }
      if (a + n < end) ghead[a + n] = true; /* a unit ends here */
      c->caps[cd] = (Cap){true, s.space, s.perms, s.base, s.len, true, m};
      c->caps[cs] = (Cap){true, s.space, P_V, s.base, s.len, false, s.perms};
      break;
    }
    case C2_REVOKE: case C2_UNDOM: { /* kill every revocable capability based in the revoker's range */
      if (!revoker(s)) { trap(c, C_CAPINV, cs); return true; }
      if (cd == cs || !DEST_OK(dcap)) { trap(c, C_CAPOP, cd); return true; }
      if (!s.len) { trap(c, C_CAPOP, cs); return true; }
      int a = gidx(s.space, s.base);
      uint16_t g = revoke_units(a, a + (int)(s.len >> GRAN_SHIFT));
      if (fn == C2_REVOKE) {
        c->caps[cd] = (Cap){true, s.space, (uint8_t)(s.gen & 63), s.base, s.len, true, g};
      } else {
        c->caps[cd] = (Cap){true, s.space, (uint8_t)(s.gen & 63), s.base, s.len, false, 0};
        c->caps[cs] = (Cap){0};
      }
      break;
    }
    case C2_SEND: { /* csend cs, ce (ce in the rd field): give cs to the node ce names */
      Cap e = dcap, g = s;
      unsigned src = cs;
      if (!live(e) || e.space != SP_EP || !(e.perms & P_W)) { trap(c, C_CAPINV, cd); return true; }
      if (!live(g)) { trap(c, C_CAPINV, src); return true; }
      uint64_t n = e.base;
#ifdef STRATA_MSGSTATS
      if (n == (uint64_t)ncores) st_blk++;
#endif
      if (n > (uint64_t)ncores || (n < (uint64_t)ncores && cores[n].halted)) { trap(c, C_CAPOP, n); return true; }
      if (n == (uint64_t)ncores) {
        if (bi_cnt == IQ) return false;
        blk_inbox[(bi_head + bi_cnt) % IQ] = (Gift){g, c->id};
        bi_cnt++;
      } else if (!inbox_push(&cores[n], g, c->id)) {
        return false;
      }
      if (!(g.perms & P_D)) c->caps[src] = (Cap){0};
      if (n == (uint64_t)ncores) blk_run();
      break;
    }
    case C2_RECV: { /* crecv cd, ce: take only from the node ce names */
      Cap e = s;
      if (!live(e) || e.space != SP_EP || !(e.perms & P_R)) { trap(c, C_CAPINV, cs); return true; }
      if (!DEST_OK(dcap)) { trap(c, C_CAPOP, cd); return true; }
      uint64_t n = e.base;
      if (n >= (uint64_t)MAXNODES || !c->iq_cnt[n]) return false;
      c->caps[cd] = c->inbox[n][0];
      for (int i = 1; i < c->iq_cnt[n]; i++) c->inbox[n][i - 1] = c->inbox[n][i];
      c->iq_cnt[n]--;
      c->takefrom = n - c->corebase;
      break;
    }
    case C2_MKEP: /* cmkep cd, rx: an endpoint for node x[rx] (send and receive, copyable) */
      if (!DEST_OK(dcap)) { trap(c, C_CAPOP, cd); return true; }
      if (b > (uint64_t)ncores) { trap(c, C_CAPOP, b); return true; }
      c->caps[cd] = (Cap){true, SP_EP, P_R | P_W | P_D, b, 1, 0, 0};
      break;
    case C2_SAVEX: /* csavex cs, rx: csave with the slot in x[rx], any slot of the table */
      if (b >= ctab_size) { trap(c, C_CAPOP, b); return true; }
      if (!live(s)) { trap(c, C_CAPINV, cs); return true; }
      if (!DEST_OK(c->ctab[b])) { trap(c, C_CAPOP, b); return true; }
      c->ctab[b] = s;
      if (!(s.perms & P_D)) c->caps[cs] = (Cap){0};
      break;
    case C2_RESTOREX: /* crestorex cd, rx: crestore from slot x[rx] */
      if (b >= ctab_size) { trap(c, C_CAPOP, b); return true; }
      if (!live(c->ctab[b])) { trap(c, C_CAPINV, b); return true; }
      if (!DEST_OK(dcap)) { trap(c, C_CAPOP, cd); return true; }
      c->caps[cd] = c->ctab[b];
      if (!(c->ctab[b].perms & P_D)) c->ctab[b] = (Cap){0};
      break;
    }
    break;
  }

  default: trap(c, C_ILLEGAL, ir); return true;
  }
  retire(c, npc);
  return true;
}

/* ------------------------------------------------------------ the fast loop */

/* The plain integer instructions (ALU, immediates, D-LS loads and stores,
 * branches, jal, jalr: the subset the JIT translates) have no effect
 * outside their core's registers, pc and D-LS. run_fast() executes a run
 * of them from a predecoded copy of the I-LS, several times faster than
 * step(): each I-LS word is decoded once into a Dec record (a handler
 * number and the operand fields), and the loop only dispatches on it.
 * It stops in front of everything else, and in front of a load or store
 * that would fault, with the core exactly as step() would have left it;
 * the caller then calls step(). The caller must not use it while the core
 * has a pending stop in user mode, or while tracing.
 *
 * Loads and stores must wait for the bytes of a device read still in
 * flight (step() does the waiting). hazard_set() records one range that
 * covers all of the core's pending reads, widened by 7 bytes downwards so
 * that one unsigned compare of the address does for every access size; the
 * fast loop, and code translated by the WebAssembly JIT, leave an access
 * that falls into it to step(), which checks exactly. The range can only
 * shrink while plain instructions run, and its bytes change only when a
 * read completes, which nothing outside the range can see.
 *
 * A record is decoded on first use and forgotten when tgetx overwrites its
 * word (dec_invalidate, next to jit_invalidate). */
enum {
  D_UNDEC = 0, /* not decoded yet */
  D_SLOW,      /* for step() */
  D_NOP,       /* a plain instruction whose only effect would be on x0 */
  D_ALU,       /* D_ALU + ALU_ADD .. D_ALU + ALU_REM */
  D_ADDI = D_ALU + 16, D_ANDI, D_ORI, D_XORI, D_SLLI, D_SRLI, D_SRAI, D_SLTI, D_SLTIU, D_LI,
  D_LD, D_LW, D_LWU, D_LH, D_LHU, D_LB, D_LBU, D_SD, D_SW, D_SH, D_SB,
  D_BEQ, D_BNE, D_BLT, D_BGE, D_BLTU, D_BGEU,
  D_JAL, D_J, D_JALR, D_JR, /* D_J, D_JR: the link register is x0 */
};
typedef struct {
  uint8_t h, rd, rs1, rs2;
  int32_t imm; /* the immediate as the handler wants it; a branch's or jal's target pc */
} Dec;
#define ILS_WORDS (ILS_BYTES / 4)
static Dec *dec_tab[MAXCORES]; /* ILS_WORDS + 1 records; a D_SLOW sentinel at the end of the I-LS (ils_size / 4) */

static void dec_one(Dec *d, uint32_t ir, uint64_t pc) {
  unsigned op = ir >> 26, rd = (ir >> 21) & 31, rs1 = (ir >> 16) & 31, rs2 = (ir >> 11) & 31;
  unsigned funct = ir & 0x7ff, imm16 = ir & 0xffff;
  int32_t simm = (int32_t)sext(imm16, 16);
  d->rd = (uint8_t)rd, d->rs1 = (uint8_t)rs1, d->rs2 = (uint8_t)rs2;
  d->imm = simm;
  d->h = D_SLOW;
  switch (op) {
  case OP_ALU:
    if (!(funct >> 4)) d->h = (uint8_t)(rd ? D_ALU + (funct & 15) : D_NOP);
    break;
  case OP_ADDI: d->h = D_ADDI; break;
  case OP_SLTI: d->h = D_SLTI; break;
  case OP_SLTIU: d->h = D_SLTIU; break;
  case OP_ANDI: d->h = D_ANDI, d->imm = (int32_t)imm16; break;
  case OP_ORI: d->h = D_ORI, d->imm = (int32_t)imm16; break;
  case OP_XORI: d->h = D_XORI, d->imm = (int32_t)imm16; break;
  case OP_SLLI: d->h = D_SLLI, d->imm = (int32_t)(imm16 & 63); break;
  case OP_SRLI: d->h = D_SRLI, d->imm = (int32_t)(imm16 & 63); break;
  case OP_SRAI: d->h = D_SRAI, d->imm = (int32_t)(imm16 & 63); break;
  case OP_LUI: d->h = D_LI, d->imm = (int32_t)((uint32_t)simm << 16); break;
  case OP_LD: case OP_LW: case OP_LWU: case OP_LH: case OP_LHU: case OP_LB: case OP_LBU:
    if (rd) d->h = (uint8_t)(D_LD + (op - OP_LD)); /* a load into x0 can still fault: step() */
    return;
  case OP_SD: case OP_SW: case OP_SH: case OP_SB: d->h = (uint8_t)(D_SD + (op - OP_SD)); return;
  case OP_BEQ: case OP_BNE: case OP_BLT: case OP_BGE: case OP_BLTU: case OP_BGEU:
    d->h = (uint8_t)(D_BEQ + (op - OP_BEQ));
    d->imm = (int32_t)((int64_t)pc + ((int64_t)simm << 2));
    return;
  case OP_JAL:
    d->h = rd ? D_JAL : D_J;
    d->imm = (int32_t)((int64_t)pc + (sext(ir & 0x1fffff, 21) << 2));
    return;
  case OP_JALR: d->h = rd ? D_JALR : D_JR; return;
  default: return;
  }
  if (d->h != D_SLOW && !rd) d->h = D_NOP; /* ALU and immediates into x0 */
}

/* Sets c's hazard range from its pending device reads: an access at
 * `addr` (of up to 8 bytes) may touch one iff addr - hz_base < hz_span. */
static void hazard_set(Core *c) {
  uint64_t lo = UINT64_MAX, hi = 0;
  for (int i = 0; i < NPEND; i++)
    if (c->pend[i].on && c->pend[i].len) {
      if (c->pend[i].ls < lo) lo = c->pend[i].ls;
      if (c->pend[i].ls + c->pend[i].len > hi) hi = c->pend[i].ls + c->pend[i].len;
    }
  if (lo >= hi) { c->hz_base = c->hz_span = 0; return; }
  c->hz_base = lo - 7; /* may wrap: the compare is modular */
  c->hz_span = hi - lo + 7;
}

/* tgetx has overwritten the I-LS range [ls, ls + len) of core c. */
static void dec_invalidate(Core *c, uint64_t ls, uint64_t len) {
  Dec *tab = dec_tab[c->id];
  if (!tab || !len) return;
  for (uint64_t w = ls / 4; w < (ls + len + 3) / 4 && w < ils_size / 4; w++) tab[w].h = D_UNDEC;
}

/* Runs up to `max` plain instructions of core c. Returns how many it
 * retired; 0 means the instruction at pc is one for step(). With
 * `stop_back` it also returns after a taken backward branch or jump (the
 * JIT counts those to find hot code). */
static uint64_t run_fast(Core *c, uint64_t max, bool stop_back) {
  if (!max || (c->pc & 3) || c->pc >= ils_size) return 0;
  Dec *tab = dec_tab[c->id];
  if (!tab) {
    tab = dec_tab[c->id] = calloc(ILS_WORDS + 1, sizeof(Dec));
    if (!tab) { perror("strata-emu"); exit(2); }
    tab[ils_size / 4].h = D_SLOW; /* running off the end: step() raises the fetch fault */
  }
  /* A code window: run only inside it, and only if it does not relocate
   * (the decode cache is by I-LS address); step() does the rest. */
  uint64_t flo = 0, fhi = ils_size;
  if (c->wstate == 1 && (c->wcsr[2] & WIN_EN)) {
    uint64_t w = c->wcsr[2], iu = ils_size / 64;
    if ((w >> 16 & 127) != (w & 127)) return 0;
    flo = (w & 127) * iu, fhi = ((w & 127) + (w >> 8 & 127)) * iu;
    if (fhi > ils_size) fhi = ils_size;
    if (c->pc < flo || c->pc >= fhi) return 0;
  }
  uint64_t *const x = c->x;
  uint8_t *const dls = c->dls;
  const int64_t *const drel = c->drel;
  const unsigned dsh = (unsigned)__builtin_ctzll(dls_size) - 6; /* address -> unit of the windows */
  Dec *d = tab + c->pc / 4;
  Dec *const dend = tab + fhi / 4;
  uint64_t left = max, target, addr;
  const uint64_t hz_base = c->hz_base, hz_span = c->hz_span, dmax = dls_size;
#define RD x[d->rd]
#define RS1 x[d->rs1]
#define RS2 x[d->rs2]
#define IMM ((uint64_t)(int64_t)d->imm)
#define PC ((uint64_t)(d - tab) * 4)
/* the D-LS address of a load or store of 2^lg bytes, or leave for step() to fault or wait */
#define ADDR(lg)                                                                       \
  addr = RS1 + IMM;                                                                    \
  if (addr > dmax - (1u << (lg)) || (addr & ((1u << (lg)) - 1))) goto out;             \
  addr += (uint64_t)drel[addr >> dsh]; /* relocated by its window, or beyond dmax */   \
  if (addr >= dmax || addr - hz_base < hz_span) goto out
#define LOAD(type, lg) { type v; ADDR(lg); memcpy(&v, dls + addr, sizeof v); RD = (uint64_t)(int64_t)v; } break
#define LOADU(type, lg) { type v; ADDR(lg); memcpy(&v, dls + addr, sizeof v); RD = v; } break
#define STORE(type, lg) { type v = (type)RD; ADDR(lg); memcpy(dls + addr, &v, sizeof v); } break
#define BRANCH(cond) if (cond) { target = IMM; goto taken; } break
  for (;;) {
    switch (d->h) {
    case D_UNDEC: {
      uint32_t ir;
      memcpy(&ir, c->ils + PC, 4);
      dec_one(d, ir, PC);
      continue;
    }
    default: goto out; /* D_SLOW */
    case D_NOP: break;
    case D_ALU + ALU_ADD: RD = RS1 + RS2; break;
    case D_ALU + ALU_SUB: RD = RS1 - RS2; break;
    case D_ALU + ALU_AND: RD = RS1 & RS2; break;
    case D_ALU + ALU_OR: RD = RS1 | RS2; break;
    case D_ALU + ALU_XOR: RD = RS1 ^ RS2; break;
    case D_ALU + ALU_SLL: RD = RS1 << (RS2 & 63); break;
    case D_ALU + ALU_SRL: RD = RS1 >> (RS2 & 63); break;
    case D_ALU + ALU_SRA: RD = (uint64_t)((int64_t)RS1 >> (RS2 & 63)); break;
    case D_ALU + ALU_SLT: RD = (int64_t)RS1 < (int64_t)RS2; break;
    case D_ALU + ALU_SLTU: RD = RS1 < RS2; break;
    case D_ALU + ALU_MUL: RD = RS1 * RS2; break;
    case D_ALU + ALU_MULHU: case D_ALU + ALU_DIVU: case D_ALU + ALU_REMU: case D_ALU + ALU_DIV:
    case D_ALU + ALU_REM:
      RD = alu((unsigned)(d->h - D_ALU), RS1, RS2);
      break;
    case D_ADDI: RD = RS1 + IMM; break;
    case D_ANDI: RD = RS1 & IMM; break;
    case D_ORI: RD = RS1 | IMM; break;
    case D_XORI: RD = RS1 ^ IMM; break;
    case D_SLLI: RD = RS1 << d->imm; break;
    case D_SRLI: RD = RS1 >> d->imm; break;
    case D_SRAI: RD = (uint64_t)((int64_t)RS1 >> d->imm); break;
    case D_SLTI: RD = (int64_t)RS1 < (int64_t)d->imm; break;
    case D_SLTIU: RD = RS1 < IMM; break;
    case D_LI: RD = IMM; break;
    case D_LD: LOADU(uint64_t, 3);
    case D_LW: LOAD(int32_t, 2);
    case D_LWU: LOADU(uint32_t, 2);
    case D_LH: LOAD(int16_t, 1);
    case D_LHU: LOADU(uint16_t, 1);
    case D_LB: LOAD(int8_t, 0);
    case D_LBU: LOADU(uint8_t, 0);
    case D_SD: STORE(uint64_t, 3);
    case D_SW: STORE(uint32_t, 2);
    case D_SH: STORE(uint16_t, 1);
    case D_SB: STORE(uint8_t, 0);
    case D_BEQ: BRANCH(RD == RS1);
    case D_BNE: BRANCH(RD != RS1);
    case D_BLT: BRANCH((int64_t)RD < (int64_t)RS1);
    case D_BGE: BRANCH((int64_t)RD >= (int64_t)RS1);
    case D_BLTU: BRANCH(RD < RS1);
    case D_BGEU: BRANCH(RD >= RS1);
    case D_JAL: RD = PC + 4; /* fall through */
    case D_J: target = IMM; goto taken;
    case D_JALR: target = (RS1 + IMM) & ~3ull; RD = PC + 4; goto taken;
    case D_JR: target = (RS1 + IMM) & ~3ull; goto taken;
    }
    d++;
    if (--left == 0 || d == dend) break; /* (at the end of the code window: step() faults) */
    continue;
  taken:
    left--;
    if (target - flo >= fhi - flo) { /* retired; the next fetch faults in step() */
      c->pc = target;
      c->instret += max - left;
      return max - left;
    }
    {
      Dec *nd = tab + target / 4;
      bool back = nd <= d;
      d = nd;
      if (!left || (stop_back && back)) break;
    }
  }
out:
  c->pc = PC;
  c->instret += max - left;
  return max - left;
#undef RD
#undef RS1
#undef RS2
#undef IMM
#undef PC
#undef ADDR
#undef LOAD
#undef LOADU
#undef STORE
#undef BRANCH
}


/* ------------------------------------------------------------ JIT mode */

/* With the JIT (emu/jit/), a core takes a quantum of up to JIT_QUANTUM
 * steps per round instead of one: translated code runs the plain integer
 * instructions, step() everything else. Only timing-visible behaviour can
 * tell the difference (see the top of this file): linear capabilities make
 * races between cores impossible to express. Tracing (-t) needs the
 * one-instruction interleaving, so it always interprets. */
#ifndef JIT_QUANTUM
#define JIT_QUANTUM 8192
#endif
static bool use_jit;
/* The WebAssembly backend (jit_backend() "wasm"): it translates only hot
 * code and leaves the rest to the fast loop, and its loads and stores
 * check the hazard range (Core.hz_base). */
static bool jit_lazy;

/* Whether the instruction at c's pc talks to another core or a device:
 * gives and takes, the inbox, far atomics, the shared revocation domains,
 * device and core-control transfers. A quantum ends in front of such an
 * instruction, so that a core meets the others only at the start of its
 * turn, after each of them has had a turn too; without that, a core could
 * run thousands of steps ahead before the others start (and, say, find a
 * core that halts in its first steps still running). */
static bool jit_meets_others(const Core *c) {
  uint32_t ir;
  if (!fetch_ir(c, &ir)) return false;
  unsigned op = ir >> 26, fn = ir & 15;
  if (op == OP_XFER) {
    uint8_t sp = c->caps[(ir >> 10) & 15].space;
    return sp == SP_DEV || sp == SP_CORE;
  }
  if (op == OP_CAP) return fn == CF_GIVE || fn == CF_TAKE || fn == CF_POLL;
  return op == OP_TAMO || op == OP_TANY || op == OP_CAP2;
}

/* Runs one quantum of core c. Returns the steps taken; 0 means the core
 * was blocked at once (as when step() returns false). */
static uint64_t run_jit(Core *c) {
  uint64_t done = 0;
  while (done < JIT_QUANTUM && !c->halted && !c->reset_req) { /* (a reset it asked for itself: before its next instruction) */
    /* A pending stop is taken at the next step. */
    if (!(c->user && c->ipend)) {
      /* Loads and stores wait for the bytes of a device read in flight:
       * the fast loop and the WebAssembly JIT check for them; the native
       * backends do not, so a core with a pending read is left to the
       * fast loop there. */
      bool pend = false;
      for (int i = 0; i < NPEND; i++) pend |= c->pend[i].on;
      hazard_set(c);
      if (!pend || jit_lazy) {
        uint64_t before = c->instret;
        jit_exec(c->id, before + (JIT_QUANTUM - done));
        done += c->instret - before;
        if (done >= JIT_QUANTUM || c->halted) break;
      }
      /* Code the JIT has not translated (the WebAssembly JIT only
       * translates hot code, and counts at backward jumps to find it). */
      if (pend || jit_lazy) {
        uint64_t n = run_fast(c, JIT_QUANTUM - done, jit_lazy);
        done += n;
        if (n) continue;
      }
    }
    if (done && jit_meets_others(c)) break;
    if (!step(c)) break; /* blocked: the core yields the rest of its turn */
    done++;
  }
  return done;
}

/* ------------------------------------------------------------ one round */

/* One machine round: every live core gets a turn (one step, or a quantum
 * with the JIT). main() below and the browser's driver (web/web.c) both
 * run the machine by calling this in a loop; the caller counts the round
 * (rounds++) first. */
enum {
  RND_RAN,      /* some core made progress */
  RND_HALTED,   /* every core has halted */
  RND_IDLE,     /* every live core is blocked on a pending device read: see `idle` */
  RND_DEADLOCK, /* every live core is blocked and nothing can wake one */
};
static unsigned long long mach_steps; /* instructions retired by all cores */
/* What an idle machine waits for: time (the tick `next` at which a WAIT or
 * VSYNC completes), input (console bytes or Ctrl-C), or both. */
static struct { bool timed, input; uint64_t next; } idle;

/* The reference interleaving (no JIT) is one instruction per live core per
 * round, and it stays exactly that; but a core does not have to execute
 * its instruction in the round that accounts for it. Plain instructions
 * touch nothing another core (or a device) can see, and nothing another
 * core does can change what they compute, so a core may run a burst of
 * them ahead with run_fast() and then sit out one round per instruction:
 * lead[i] is how many rounds core i has still to sit out. Whenever it
 * executes anything else it is back in step with the machine, so every
 * instruction with an outside effect happens in the same round, in the
 * same order and at the same instret as without the bursts.
 *   - Not while tracing (the trace is written in round order).
 *   - A user-mode core can be interrupted by another core (core control),
 *     and the interrupt is taken at an exact instruction. So it only runs
 *     ahead over rounds in which no other core can execute anything but
 *     plain instructions (user_burst): every other live core is sitting
 *     out a lead that long, or is blocked with nothing having happened
 *     since that could unblock it (slow_events), and, with the virtual
 *     timer, no timer deadline falls into those rounds. (With the real
 *     timer the round in which a deadline is seen is a matter of host
 *     timing anyway.)
 *   - A device read in flight completes in some later round and changes
 *     its D-LS bytes; the burst stops in front of a load or store that
 *     may touch them (the hazard range), and step() waits as ever.
 * When every core that is not sitting out is blocked, the coming rounds
 * change nothing until the first lead runs out or a pending device read
 * completes: they are counted wholesale, up to the round of the next
 * timer deadline (virtual time; in real time, and for input, a completion
 * is asynchronous anyway and is simply seen at the next real round). */
#define FAST_BURST 4096
static uint64_t lead[MAXCORES];
static bool fast_off;                     /* tracing: every instruction through step() */
static unsigned long long opt_break_at;   /* -b: press Ctrl-C after this many steps (for tests) */
static unsigned long long opt_max_steps;  /* -m: 0 = no limit */

static uint64_t blocked_at[MAXCORES]; /* slow_events when core i last found itself blocked */

/* How many rounds user-mode core i may run ahead (0: none); see above. */
static uint64_t user_burst(int i) {
  if (cores[i].ipend || opt_break_at) return 0; /* (-b presses Ctrl-C at an exact step count) */
  uint64_t n = FAST_BURST;
  for (int j = 0; j < ncores; j++) {
    if (j == i || cores[j].halted) continue;
    if (lead[j]) n = lead[j] + 1 < n ? lead[j] + 1 : n; /* its next real step comes after ours of that round */
    else if (blocked_at[j] != slow_events) return 0;
  }
  if (npending && virtual_time)
    for (int j = 0; j < ncores; j++)
      for (int k = 0; k < NPEND; k++) {
        Pending *p = &cores[j].pend[k];
        uint64_t t = !p->on ? UINT64_MAX : p->port == DEV_TIMER + TMR_WAIT ? tmr_deadline
                     : p->port == DEV_FBCTL + FBC_VSYNC ? p->target : UINT64_MAX;
        if (t >= UINT64_MAX / 100) continue;
        if (t * 100 <= rounds) return 0;
        if (t * 100 - rounds < n) n = t * 100 - rounds; /* the round that sees the deadline is not ours to run early */
      }
  return n;
}

static int round_idle(void);

static int machine_round(void) {
  pend_service();
  bool any_live = false, progress = false;
  uint64_t longest = 0;
  for (int i = 0; i < ncores; i++) /* resets cores asked for themselves (in the last round) */
    if (cores[i].reset_req) { cores[i].reset_req = false; core_reset(&cores[i]); progress = true; }
  if (use_jit) {
    for (int i = 0; i < ncores; i++) {
      Core *c = &cores[i];
      if (c->halted) continue;
      any_live = true;
      uint64_t n = run_jit(c);
      if (n) { progress = true; mach_steps += n; longest = n > longest ? n : longest; }
    }
    if (longest > 1) rounds += longest - 1; /* JIT: a round took that many steps */
  } else {
    int nlive = 0, nlead = 0;
    bool stepped = false;
    uint64_t minlead = UINT64_MAX;
    for (int i = 0; i < ncores; i++) nlive += !cores[i].halted;
    any_live = nlive > 0;
    for (int i = 0; i < ncores; i++) {
      Core *c = &cores[i];
      if (c->halted) continue;
      if (!lead[i]) {
        uint64_t n = 0;
        if (!fast_off) {
          uint64_t burst = !c->user ? FAST_BURST : nlive == 1 ? (c->ipend ? 0 : FAST_BURST) : user_burst(i);
          if (burst) {
            hazard_set(c);
            n = run_fast(c, burst, false);
          }
        }
        if (!n) {
          if (step(c)) { progress = stepped = true; c->traced = false; mach_steps++; slow_events++; }
          else blocked_at[i] = slow_events;
          continue;
        }
        lead[i] = n;
      }
      lead[i]--; /* this round's instruction of core i (already executed) */
      progress = true;
      mach_steps++;
      nlead++;
      if (lead[i] < minlead) minlead = lead[i];
    }
    if (nlead && !stepped && minlead) {
      /* the next minlead rounds: nlead instructions each, nothing else */
      uint64_t m = minlead, n = (uint64_t)nlead;
      if (npending && virtual_time) /* the first round that sees a deadline must be a real one */
        for (int i = 0; i < ncores; i++)
          for (int k = 0; k < NPEND; k++) {
            Pending *p = &cores[i].pend[k];
            uint64_t t = !p->on ? UINT64_MAX : p->port == DEV_TIMER + TMR_WAIT ? tmr_deadline
                         : p->port == DEV_FBCTL + FBC_VSYNC ? p->target : UINT64_MAX;
            if (t >= UINT64_MAX / 100) continue;
            uint64_t due = t * 100; /* the first round with now_ticks() >= t */
            m = due <= rounds + 1 ? 0 : due - rounds - 1 < m ? due - rounds - 1 : m;
          }
      /* -b and -m act at the round in which the step count reaches them */
      if (opt_break_at && mach_steps < opt_break_at && (opt_break_at - mach_steps + n - 1) / n < m)
        m = (opt_break_at - mach_steps + n - 1) / n;
      if (opt_max_steps && mach_steps < opt_max_steps && (opt_max_steps - mach_steps + n - 1) / n < m)
        m = (opt_max_steps - mach_steps + n - 1) / n;
      if ((opt_break_at && mach_steps >= opt_break_at) || (opt_max_steps && mach_steps >= opt_max_steps)) m = 0;
      rounds += m;
      mach_steps += m * n;
      for (int i = 0; i < ncores; i++)
        if (!cores[i].halted && lead[i] >= m) lead[i] -= m;
    }
  }
  if (!any_live) return RND_HALTED;
  if (progress) return RND_RAN;
  return round_idle();
}

/* Every live core is blocked. That is a deadlock unless a pending device
 * read can still complete: time passes for WAIT and VSYNC; input or Ctrl-C
 * can arrive while the terminal or window is open. Sets `idle`. */
static int round_idle(void) {
  idle.timed = idle.input = false;
  idle.next = UINT64_MAX;
  for (int i = 0; i < ncores; i++)
    for (int k = 0; k < NPEND; k++) {
      Pending *p = &cores[i].pend[k];
      if (!p->on) continue;
      if (p->port == DEV_TIMER + TMR_WAIT) { idle.timed = true; idle.next = idle.next < tmr_deadline ? idle.next : tmr_deadline; }
      else if (p->port == DEV_FBCTL + FBC_VSYNC) { idle.timed = true; idle.next = idle.next < p->target ? idle.next : p->target; }
      else if (p->port == DEV_CONSOLE + CON_IN) idle.input |= host_input_live();
      else if (p->port == DEV_CONSOLE + CON_BREAK) idle.input |= host_break_live();
      else if (p->port == DEV_NET + NET_RX) idle.input |= net_live(); /* a packet may come from the peer */
      else if (p->port == DEV_POINTER + PTR_EVENT) idle.input |= host_ptr_live();
    }
  uint64_t now = now_ticks();
  if (idle.timed && idle.next > now && idle.next - now > (1ull << 40)) idle.timed = false; /* a deadline nobody will see */
  return idle.timed || idle.input ? RND_IDLE : RND_DEADLOCK;
}

/* ------------------------------------------------------------ driver */

#define USAGE                                                                                         \
  "usage: strata-emu [-c ncores] [-t trace.txt] [-m max_steps] [-d disk.img] [-i input.txt]\n"       \
  "                  [-P pointer.txt] [-b steps] [-T real|virtual] [-g none] [-F frame.ppm]\n"             \
  "                  [-z scale] [-r WxH] [-S entries] [-X entries] [-L D[,I]]\n"                                 \
  "                  [-H] [-N mode] [-a] [-A sound.wav] [--no-pmap] [-J|-j] image.stx\n"                                                                     \
  "  -c N        cores (1..15, default 4)\n"                                                          \
  "  -t FILE     write an instruction trace\n"                                                        \
  "  -m N        stop after N steps (timeout)\n"                                                      \
  "  -d FILE     block device image\n"                                                                \
  "  -w FILE     at the end, write the disk as it then is to FILE (may be the -d file)\n"            \
  "  --disk-cut N    the disk's power goes after N blocks written: write it (-w) and end\n"          \
  "  --disk-cache S  with --disk-cut: blocks not yet flushed are lost at random (seed S)\n"          \
  "  -i FILE     console input from FILE (default: the terminal / stdin)\n"                          \
  "  -P FILE     scripted pointer input (see common/display.h)\n"                                   \
  "  -b N        press Ctrl-C after N steps\n"                                                        \
  "  -S N        capability save-table entries per core (64..256, default 256)\n"                     \
  "  -X N        overlay map entries per core (4..16, default 16)\n"                                  \
  "  -L D[,I]    each core's D-LS and I-LS in KiB (powers of two, 4..64; I = D if omitted; default 64)\n"                                  \
  "  -T MODE     timer: real (host microseconds, default) or virtual (rounds / 100)\n"               \
  "  -g none     never open a window (PRESENT still records the frame)\n"                            \
  "  -g shm:PATH no window: the display is shared through the file PATH with a viewer\n" \
  "              that shows several machines at once (tools/strata-wlan.c, common/wlan.h)\n"                            \
  "  -F FILE     at exit, write the frame as of the last PRESENT as a binary PPM\n"                          \
  "  -z N        window scale (default 1)\n"                                                         \
  "  -r WxH      framebuffer size (default 1280x800; width a multiple of 8, 320x200..2560x1600)\n"   \
  "  -H          when every core has halted, keep the window open until it is closed\n"         \
  "  -N MODE     network: none (default), loop, peer, nat, udp:LPORT:HOST:RPORT, lan[:HOST[:PORT]][,name=N]\n" \
  "              (a switch's LAN: tools/strata-switch.c; common/net.h has them all)\n" \
  "  -a          the machine has the sound device (common/sound.h); it plays through the host's\n" \
  "              audio when there is a window\n"                                                  \
  "  -A FILE     the same, and what it plays is written to FILE as a WAV at exit\n"               \
  "  --no-pmap   the machine has no written-page map (common/platform.h: DEV_PMAP)\n"         \
  "  -J / -j     run with the JIT / only interpret (default: the JIT, except with -t or\n"     \
  "              -T virtual, which keep the exact one-instruction interleaving)\n"                \
  "  --debug WHERE  run under the debug engine, stopped at the first instruction: WHERE is\n"   \
  "              a TCP port (raw JSON lines, WebSocket and the web debugger on the same port),\n" \
  "              unix:PATH or stdio (doc/debug-protocol.md; strata-dbg starts it this way)\n"  \
  "  --map FILE  a symbol map (sasm -g) for the debugger; image.map is loaded by itself\n"     \
  "  --os DIR    StrataOS awareness: DIR/kernel.map, DIR/prog/NAME.map, the kernel's tables\n" \
  "  --www DIR   the files the debug port serves to a browser (default: site/)\n"            \
  "  --history N  time travel's memory, MiB (deterministic runs: -T virtual; default 512)\n" \
  "  --bus-stats FILE  at exit, the far-bus transactions by issuer and target (tools/busstats.py)\n" \
  "  --t2-kib N  the platform table gives the cluster store N KiB (default 256; the FPGA builds: 64)\n"

/* Ctrl-C now: completes the oldest pending break read, or is remembered. */
static void press_break(void) {
  host_breaks++;
  pend_service();
}

/* ------------------------------------------------------------ the debug engine */

#include "debug.c" /* --debug: breakpoints, state queries, time travel, the protocol */


int main(int argc, char **argv) {
#ifdef STRATA_MSGSTATS
  if (getenv("STRATA_MSGSTATS")) atexit(st_dump);
#endif
#ifdef STRATA_LSSTATS
  if (getenv("STRATA_LSSTATS")) atexit(lss_dump);
  if (getenv("STRATA_LSLOG") && !(lss_log = fopen(getenv("STRATA_LSLOG"), "w"))) { perror("STRATA_LSLOG"); exit(2); }
#endif
  const char *path = NULL, *in_path = NULL, *ppm = NULL;
  const char *disk_path = NULL;
  bool gfx = true, hold = false, snd_opt = false;
  const char *snd_wav_opt = NULL;
  unsigned fb_w = FB_DEF_WIDTH, fb_h = FB_DEF_HEIGHT;
  int scale = 1;
  int jit_opt = -1; /* -J 1, -j 0, else the default */
  for (int i = 1; i < argc; i++) {
    bool more = i + 1 < argc;
    if (!strcmp(argv[i], "-d") && more) disk_path = argv[++i];
    else if (!strcmp(argv[i], "-w") && more) disk_out_path = argv[++i];
    else if (!strcmp(argv[i], "--disk-cut") && more) { disk_cutting = true; disk_cut_at = strtoull(argv[++i], NULL, 0); }
    else if (!strcmp(argv[i], "--disk-cache") && more) { disk_caching = true; disk_cache_seed = strtoull(argv[++i], NULL, 0); }
    else if (!strcmp(argv[i], "-b") && more) opt_break_at = strtoull(argv[++i], NULL, 0);
    else if (!strcmp(argv[i], "-S") && more) {
      ctab_size = strtoull(argv[++i], NULL, 0);
      if (ctab_size < CTAB_MIN || ctab_size > CTAB_MAX) { fputs("strata-emu: -S: 64..256\n", stderr); return 2; }
    }
    else if (!strcmp(argv[i], "-L") && more) {
      unsigned dk, ik;
      if (!ls_parse(argv[++i], &dk, &ik)) { fputs("strata-emu: -L D[,I]: KiB, powers of two, 4..64\n", stderr); return 2; }
      dls_size = dk * 1024ull, ils_size = ik * 1024ull;
    }
    else if (!strcmp(argv[i], "-X") && more) {
      nxmap = (unsigned)strtoul(argv[++i], NULL, 0);
      if (nxmap < NXMAP_MIN || nxmap > NXMAP_MAX) { fputs("strata-emu: -X: 4..16\n", stderr); return 2; }
    }
    else if (!strcmp(argv[i], "-i") && more) in_path = argv[++i];
    else if (!strcmp(argv[i], "--bus-stats") && more) bus_path = argv[++i];
    else if (!strcmp(argv[i], "--t2-kib") && more) {
      t2_kib = (unsigned)strtoul(argv[++i], NULL, 0);
      if (t2_kib < 4 || t2_kib > T2_BYTES / 1024) { fputs("strata-emu: --t2-kib: 4..256\n", stderr); return 2; }
    }
    else if (!strcmp(argv[i], "-P") && more) {
      if (!host_ptr_script_open(argv[++i])) { perror(argv[i]); return 2; }
    }
    else if (!strcmp(argv[i], "-t") && more) {
      trace = fopen(argv[++i], "w");
      if (!trace) { perror("trace"); return 2; }
    } else if (!strcmp(argv[i], "-m") && more) opt_max_steps = strtoull(argv[++i], NULL, 0);
    else if (!strcmp(argv[i], "-c") && more) {
      ncores = atoi(argv[++i]);
      if (ncores < 1 || ncores > MAXCORES) { fprintf(stderr, "bad core count (1..%d)\n", MAXCORES); return 2; }
    } else if (!strcmp(argv[i], "-T") && more) {
      const char *m = argv[++i];
      if (!strcmp(m, "virtual")) virtual_time = true;
      else if (!strcmp(m, "real")) virtual_time = false;
      else { fputs(USAGE, stderr); return 2; }
    } else if (!strcmp(argv[i], "-g") && more) {
      const char *m = argv[++i];
      if (!strcmp(m, "none")) gfx = false;
      else if (!strcmp(m, "window") || !strcmp(m, "sdl")) gfx = true;
      else if (!strncmp(m, "shm:", 4) && m[4]) host_shm_path = m + 4;
      else { fputs(USAGE, stderr); return 2; }
    } else if (!strcmp(argv[i], "-F") && more) ppm = argv[++i];
    else if (!strcmp(argv[i], "-r") && more) {
      if (!fb_parse_geometry(argv[++i], &fb_w, &fb_h)) { fprintf(stderr, "bad -r (WxH, width a multiple of 8, 320x200..2560x1600)\n"); return 2; }
    } else if (!strcmp(argv[i], "-z") && more) {
      scale = atoi(argv[++i]);
      if (scale < 1 || scale > 8) { fprintf(stderr, "bad scale (1..8)\n"); return 2; }
    } else if (!strcmp(argv[i], "-H")) hold = true;
    else if (!strcmp(argv[i], "-N") && more) {
#ifndef __EMSCRIPTEN__
      net_argv0 = argv[0];
#endif
      if (!net_host_open(argv[++i])) return 2;
    } else if (!strcmp(argv[i], "-a")) snd_opt = true;
    else if (!strcmp(argv[i], "--no-pmap")) pmap_present = false;
    else if (!strcmp(argv[i], "-A") && more) { snd_opt = true; snd_wav_opt = argv[++i]; }
    else if (dbg_option(argc, argv, &i)) continue;
    else if (!strcmp(argv[i], "-J")) jit_opt = 1;
    else if (!strcmp(argv[i], "-j")) jit_opt = 0;
    else if (argv[i][0] != '-' && !path) path = argv[i];
    else { fputs(USAGE, stderr); return 2; }
  }
  if (!path) { fputs(USAGE, stderr); return 2; }

  StxImage img;
  stx_load(path, &img);
  if (img.dls_size > dls_size || img.ils_size > ils_size) { /* the machine has no room for it */
    fprintf(stderr, "strata-emu: %s needs %u KiB of D-LS and %u KiB of I-LS; this machine has %llu and %llu (-L)\n",
            path, (img.dls_size + 1023) / 1024, (img.ils_size + 1023) / 1024, (unsigned long long)(dls_size / 1024),
            (unsigned long long)(ils_size / 1024));
    return 2;
  }
  if (!host_input_open(in_path)) { perror("input"); return 2; }
  host_clock_start();
  host_wall_start(!virtual_time);
  host_display_init(gfx, scale, ppm, fb_w, fb_h);
#ifndef __EMSCRIPTEN__
  if (host_shm && net_mode == NET_LAN) { /* (the viewer shows the address and the name the switch gave) */
    snprintf(host_shm->lan_name, sizeof host_shm->lan_name, "%s", net_lan_name);
    __atomic_store_n(&host_shm->lan_n, net_hint, __ATOMIC_RELEASE);
  }
#endif
  disk = stx_disk_load(disk_path, &disk_blocks);
  plat_build_fb(plat_rom, ncores, disk_blocks, fb_w, fb_h, ctab_size, nxmap, (unsigned)(dls_size / 1024),
                (unsigned)(ils_size / 1024));
  if (!pmap_present) plat_len = plat_drop_pmap(plat_rom); /* a machine without the written-page map */
  if (snd_opt) { /* a machine with the sound device */
    if (!snd_host_init(snd_wav_opt)) { perror(snd_wav_opt); return 2; }
    plat_len = plat_add_sound(plat_rom, plat_len);
  }
  memset(pmap, 0xff, sizeof pmap); /* power-on: every page may hold anything */
  if (t2_kib != T2_BYTES / 1024) { /* a smaller cluster store in the table (an FPGA build's) */
    plat_put(plat_rom + 32 + 1 * 32 + 24, t2_kib * 1024ull, 8);
    plat_put(plat_rom + 16, 0, 4);
    uint32_t sum = 0;
    for (unsigned i = 0; i < plat_len; i++) sum += plat_rom[i];
    plat_put(plat_rom + 16, sum, 4);
  }
  if (bus_path) atexit(bus_dump);
  blk_ident(blk_rom, disk_blocks);
  t2 = img.t2;
  t3 = img.t3;
  boot_ils = img.ils; boot_dls = img.dls; /* a reset reloads a core's Local Stores from these */
  host_scan = t3 + FB_BASE; /* the display scans out live memory */
  for (int i = 0; i < ncores; i++) {
    Core *c = &cores[i];
    c->id = i;
    memcpy(c->dls, img.dls, dls_size); /* (the image has nothing above: checked above) */
    memcpy(c->ils, img.ils, ils_size);
    c->x[2] = dls_size; /* sp: the top of the D-LS */
    if (i == 0) {
      c->caps[0] = (Cap){true, SP_T3, P_R | P_W | P_X, 0, T3_BYTES, 0, 0};
      c->caps[1] = (Cap){true, SP_T2, P_R | P_W | P_X, 0, T2_BYTES, 0, 0};
    }
    c->caps[2] = (Cap){true, SP_DEV, P_W | P_D, 0, 1, 0, 0};
    if (i == 0) {
      c->caps[3] = (Cap){true, SP_DEV, P_R | P_W | P_D, 0, DEV_SPACE_LEN, 0, 0};
      c->caps[4] = (Cap){true, SP_CORE, P_W | P_D, 0, (uint64_t)ncores * 8, 0, 0}; /* core control */
    }
  }

  /* The JIT is for running programs fast; traces and the virtual timer
   * are for reproducing the reference interleaving, so they interpret. */
  fast_off = trace != NULL;
#ifdef NO_FAST /* a build for checking the fast paths against plain step() */
  fast_off = true;
#endif
#ifdef STRATA_LSSTATS /* (every store through step(), where it is seen) */
  fast_off = true;
  jit_opt = 0;
#endif
  use_jit = !trace && (jit_opt >= 0 ? jit_opt == 1 : !virtual_time);
  if (use_jit) {
    JitLayout lay = {offsetof(Core, x),     offsetof(Core, pc),      offsetof(Core, instret), offsetof(Core, dls),
                     offsetof(Core, ils),   offsetof(Core, hz_base), offsetof(Core, drel),    offsetof(Core, irel),
                     dls_size,              ils_size};
    use_jit = jit_init(&lay, cores, sizeof(Core), ncores);
    jit_lazy = use_jit && !strcmp(jit_backend(), "wasm");
    if (!use_jit && jit_opt == 1) fprintf(stderr, "strata-emu: no JIT on this host; interpreting\n");
  }

  if (dbg_on) dbg_setup(path, in_path, disk_path); /* (--debug: before the first round) */
#ifdef __EMSCRIPTEN__
  /* In the browser, web/web.c (which includes this file) runs the rounds a
   * slice at a time from the worker's loop: the machine is set up, return. */
  (void)hold;
  return web_start();
#endif
  if (dbg_on) return dbg_main(hold); /* the engine's loop instead of the one below */
  uint64_t poll_at = 0;
  for (;;) {
    rounds++;
    if (opt_break_at && mach_steps >= opt_break_at) { /* a simulated Ctrl-C */
      opt_break_at = 0;
      press_break();
    }
    host_ptr_script_run(mach_steps); /* -P */
    if (rounds >= poll_at || use_jit) { /* now and then: terminal input, window events */
      poll_at = rounds + 4096;
      host_poll();
      net_host_poll();
      if (host_quit) break;
    }
    int r = machine_round();
    if (r == RND_HALTED) {
      if (hold) host_hold();
      break;
    }
    if (r == RND_DEADLOCK) { fprintf(stderr, "deadlock: every live core is blocked\n"); return 1; }
    if (r == RND_IDLE && host_ptr_script_stepped()) { /* no step can come first: its time has come */
      host_ptr_script_do();
      continue;
    }
    if (r == RND_IDLE) {
      uint64_t now = now_ticks(), next = idle.next;
      fflush(stdout);
      if (virtual_time && idle.timed && !idle.input) {
        rounds = next * 100; /* nothing else can happen first: skip ahead */
      } else {
        uint64_t wait = !idle.timed ? 1000 : next <= now ? 0 : next - now < 1000 ? next - now : 1000;
        host_poll_input();
        net_host_poll();
        host_pump();
        if (host_quit) break;
        if (wait) usleep((useconds_t)wait);
        if (virtual_time) rounds += 100 * wait; /* interactive: let virtual time keep pace */
      }
    }
    if (opt_max_steps && mach_steps >= opt_max_steps) { fprintf(stderr, "timeout after %llu steps\n", mach_steps); return 1; }
  }
  fflush(stdout);
  if (trace) fclose(trace);
  if (disk_out_path) stx_disk_save(disk_out_path, disk, disk_blocks);
  return faulted ? 1 : 0;
}
