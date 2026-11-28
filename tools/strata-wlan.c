/* strata-wlan: several StrataOS machines on one LAN, in one window.
 *
 *   strata-wlan [-n N] [-u] [-r] [-f | -k] [-w] [-z fit|PERCENT] [-p PORT] [-c CORES]
 *               [-d DISK] [-o DIR] [-T SCRIPT]
 *
 * It starts a switch (tools/strata-switch.c) unless one listens on PORT, and N
 * machines on it (alpha, beta, ... = 10.0.0.1, 10.0.0.2, ...), each a
 * simulator process of its own with its display shared through a file (-g
 * shm:PATH, common/wlan.h), and shows them all:
 *
 *   tiles     one window, the machines in a grid, each with a strip (name,
 *             address, emulator or RTL, running or halted). The bar on top:
 *             tiles or windows, the zoom (a slider from 10% to 400%, - and +,
 *             Fit, 100%).
 *   windows   one window per machine (resizable; the picture keeps its
 *             proportions). Closing one goes back to the tiles.
 *   zoom      Fit: the largest that shows every tile (one machine when one is
 *             maximised); a percentage: 100% is one framebuffer pixel per
 *             point, as the simulator's own window; past the window the grid
 *             scrolls (the wheel over the strips or the gaps, or Shift+wheel).
 *
 * Keys go to the machine with the focus (its strip and frame are lit); a click
 * gives it, so does MOD+1..9. The pointer goes to the machine under it. MOD
 * is Cmd (or Ctrl+Shift together, where there is no Cmd):
 *   MOD+=  MOD+-   zoom in, out (steps), as does MOD+wheel
 *   MOD+0          Fit <-> 100%
 *   MOD+1..9       the focus to that machine; MOD+[ MOD+] the one before, after
 *   MOD+Enter      maximise the focused machine, or back to all (also: double-
 *                  click its strip)
 *   MOD+T          tiles <-> windows
 *   MOD+R          start the focused machine again once it has halted
 *   MOD+Q          quit (the machines' runs end; their disks stay)
 *
 *   -n N      machines (1..60, default 4; alpha .. omega, then m25 .. m60)
 *   -u        the switch's NAT uplink (strata-switch -n), when this starts it
 *   -r        the first machine is the RTL simulator (-T virtual: slow)
 *   -f        fresh disks
 *   -k        keep each machine's disk even when the disk it was copied from
 *             has changed since (the OS rebuilt): for files made on it
 *             (without -f or -k: a machine keeps DIR/NAME.img between runs
 *             while the disk it came from is the same: path, size and time,
 *             kept in DIR/NAME.img.src; a new one is copied when that changed)
 *   -w        start with a window per machine
 *   -z        the zoom to start with (default fit)
 *   -p        the switch's port (default 8766)
 *   -c        the emulator's cores (default 12: with 8, the window server
 *             leaves no core for the network server)
 *   -d        the disk the machines' disks are copied from (default the build
 *             directory's disk-wlan.img: each starts its network server, then
 *             the window server)
 *   -o        where the machines' disks, displays and consoles go (default the
 *             build directory's wlan/): NAME.img, NAME.fb, NAME.console
 *   -T        run a script instead of waiting for the user (tools/test-wlan.sh):
 *               wait SECONDS | waitfor NAME TEXT (in its console, 120 s) |
 *               focus NAME | type TEXT (\n, \t, \\ as in C) | click NAME X Y |
 *               break (Ctrl-C for the machine in focus) |
 *               zoom fit|PERCENT | mode tiles|windows | max | snap FILE.ppm
 *               (the window as drawn) | frame NAME FILE.ppm (that machine's
 *               picture) | tiles FILE (each tile's picture: NAME X Y W H, in
 *               the snapshot's pixels) | quit (a script that ends without
 *               it leaves the machines to the user: make swarm-demo)
 *
 * The simulators are looked for next to this program (strata-emu, strata-rtl,
 * strata-switch, bootrom.stx). Needs SDL2. */
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "../common/wlan.h"
#include "wlan-font.h" /* (generated: os/lib/font/gen_font.py --c) */

#define MAXM 60                /* the switch's numbers in a room (SW_HOSTS) */
#define NGREEK 24
static const char *names[NGREEK] = {"alpha", "beta",  "gamma",   "delta", "epsilon", "zeta", "eta",     "theta",
                                  "iota",  "kappa", "lambda",  "mu",    "nu",      "xi",   "omicron", "pi",
                                  "rho",   "sigma", "tau",     "upsilon", "phi",   "chi",  "psi",     "omega"};

typedef struct {
  const char *name;
  int n;                       /* host number: 10.0.0.n */
  bool rtl;
  pid_t pid;                   /* 0: not running */
  int status;                  /* its exit status, once it has ended */
  bool ended;
  char img[1024], fb[1024], con[1024];
  WlanShm *shm;
  size_t size;
  uint32_t w, h, seq;
  SDL_Texture *tex;            /* in the tiles' renderer */
  SDL_Window *win;             /* windows mode */
  SDL_Renderer *wren;
  SDL_Texture *wtex;
  double wzoom;                /* its window's zoom (0: fit the window) */
  SDL_Rect pic, strip;         /* tiles: where its picture and strip are (output pixels) */
  bool shown;                  /* has a tile now */
} Mach;
static Mach m[MAXM];
static int nm = 4;

static char dir[1024], bin[1024], disk[1024], rom[1024];
static unsigned port = 8766, cores = 12;   /* (12, as make boot: the window server and the network server need them) */
static bool uplink, rtl0, fresh, keep_disks, windows_mode;
static double zoom = 0;        /* 0: fit; else 0.10 .. 4.00 */
static int focus = 0, maxed = -1;
static int sx, sy;             /* tiles: the scroll offset (output pixels) */
static bool dragging_slider;
static int over = -1, pressed_on = -1; /* the machine under the pointer; the one a button went down on */
static uint32_t last_strip_click;
static int last_strip_m = -1;

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *atlas;     /* the body font, white on transparent */
static int ow, oh;             /* the window's output size, pixels */
static double ds = 1;          /* output pixels per point */
static int ts = 1;             /* text scale */
static bool redraw = true, quitting;
static SDL_Rect r_tiles, r_windows, r_minus, r_plus, r_track, r_fit, r_100; /* the bar's controls */
static FILE *script;
static bool script_mode;

static const double steps[] = {0.10, 0.25, 0.33, 0.50, 0.67, 0.75, 0.90, 1.00, 1.10, 1.25, 1.50, 1.75, 2.00, 2.50, 3.00, 4.00};
#define NSTEPS (int)(sizeof steps / sizeof steps[0])

static uint64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
static void shutdown_all(void);
static void die(const char *fmt, const char *a) {
  fprintf(stderr, "strata-wlan: ");
  fprintf(stderr, fmt, a);
  fprintf(stderr, "\n");
  shutdown_all();                                       /* (the machines do not outlive us) */
  exit(1);
}

/* ------------------------------------------------------------ machines */
static bool copy_file(const char *from, const char *to) {
  int a = open(from, O_RDONLY), b = a >= 0 ? open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;
  if (a < 0 || b < 0) { if (a >= 0) close(a); return false; }
  char buf[1 << 16];
  ssize_t r;
  bool ok = true;
  while ((r = read(a, buf, sizeof buf)) > 0)
    if (write(b, buf, (size_t)r) != r) { ok = false; break; }
  close(a);
  close(b);
  return ok && r == 0;
}
static bool listening(unsigned p) {
  int c = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)p);
  a.sin_addr.s_addr = htonl(0x7f000001u);
  bool ok = c >= 0 && connect(c, (struct sockaddr *)&a, sizeof a) == 0;
  if (c >= 0) close(c);
  return ok;
}
static void start_switch(void) {
  if (listening(port)) { fprintf(stderr, "strata-wlan: using the switch already on 127.0.0.1:%u\n", port); return; }
  char exe[1100], ps[16], logf[1100];
  snprintf(exe, sizeof exe, "%s/strata-switch", bin);
  snprintf(ps, sizeof ps, "%u", port);
  snprintf(logf, sizeof logf, "%s/switch.log", dir);
  pid_t p = fork();
  if (p == 0) {
    setsid();
    if (fork()) _exit(0);
    int nul = open("/dev/null", O_RDWR), lf = open(logf, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    dup2(nul, 0); dup2(nul, 1); dup2(lf >= 0 ? lf : nul, 2);
    char *av[] = {exe, (char *)"-a", (char *)"127.0.0.1", (char *)"-p", ps, (char *)"-x", (char *)"60",
                  uplink ? (char *)"-n" : NULL, NULL};
    execv(exe, av);
    _exit(127);
  }
  if (p > 0) waitpid(p, NULL, 0);
  for (int i = 0; i < 100 && !listening(port); i++) usleep(50000);
  if (!listening(port)) die("the switch did not start (its log: %s)", logf);
  fprintf(stderr, "strata-wlan: a switch on 127.0.0.1:%u%s (log: %s; pages: ws://127.0.0.1:%u/)\n", port,
          uplink ? " with the NAT uplink" : "", logf, port);
}
static void unmap(Mach *k) {
  if (k->shm) munmap(k->shm, k->size);
  k->shm = NULL;
}
/* What a machine's disk was copied from: the source's path, size and time. */
static void disk_stamp(char *out, size_t n) {
  struct stat st;
  char real[1024];
  if (!realpath(disk, real)) snprintf(real, sizeof real, "%s", disk);
  if (stat(disk, &st)) memset(&st, 0, sizeof st);
  snprintf(out, n, "%s %lld %lld\n", real, (long long)st.st_size, (long long)st.st_mtime);
}
static void launch(Mach *k) {
  char src[1100], want[1200], had[1200] = "";
  snprintf(src, sizeof src, "%s.src", k->img);
  disk_stamp(want, sizeof want);
  FILE *f = fopen(src, "r");
  if (f) { if (!fgets(had, sizeof had, f)) had[0] = 0; fclose(f); }
  bool missing = access(k->img, F_OK) != 0, changed = !missing && strcmp(had, want);
  if (fresh || missing || (changed && !keep_disks)) {
    if (changed && !fresh)
      fprintf(stderr, "strata-wlan: %s: a fresh disk (%s changed since %s's was copied from it; -k keeps old disks)\n",
              k->name, disk, k->name);
    if (!copy_file(disk, k->img)) die("cannot copy the disk to %s", k->img);
    if ((f = fopen(src, "w"))) { fputs(want, f); fclose(f); }
  } else if (changed)
    fprintf(stderr, "strata-wlan: %s: keeping its disk, copied from an older %s (-k)\n", k->name, disk);
  unmap(k);
  unlink(k->fb);
  k->seq = 0;
  k->ended = false;
  char exe[1100], g[1100], net[256], cs[16];
  snprintf(exe, sizeof exe, "%s/%s", bin, k->rtl ? "strata-rtl" : "strata-emu");
  snprintf(g, sizeof g, "shm:%s", k->fb);
  snprintf(net, sizeof net, "lan:127.0.0.1:%u,name=%s,ip=%d,nostart", port, k->name, k->n);
  snprintf(cs, sizeof cs, "%u", cores);
  pid_t p = fork();
  if (p == 0) {
    int nul = open("/dev/null", O_RDONLY), cf = open(k->con, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    dup2(nul, 0);
    if (cf >= 0) { dup2(cf, 1); dup2(cf, 2); }
    if (k->rtl) {
      char *av[] = {exe, (char *)"-T", (char *)"virtual", (char *)"-g", g, (char *)"-N", net, (char *)"-d", k->img, rom, NULL};
      execv(exe, av);
    } else {
      char *av[] = {exe, (char *)"-c", cs, (char *)"-g", g, (char *)"-N", net, (char *)"-d", k->img, rom, NULL};
      execv(exe, av);
    }
    _exit(127);
  }
  k->pid = p > 0 ? p : 0;
  if (p < 0) k->ended = true;
}
/* The machine's shared display, once it has made it. */
static void try_map(Mach *k) {
  if (k->shm) return;
  int fd = open(k->fb, O_RDWR);
  if (fd < 0) return;
  struct stat st;
  if (fstat(fd, &st) || (size_t)st.st_size < WLAN_PIX) { close(fd); return; }
  void *p = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (p == MAP_FAILED) return;
  WlanShm *s = (WlanShm *)p;
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if (memcmp(s->magic, WLAN_MAGIC, 8) || wlan_file_size(s->w, s->h) > (uint64_t)st.st_size) { munmap(p, (size_t)st.st_size); return; }
  k->shm = s;
  k->size = (size_t)st.st_size;
  if (k->w != s->w || k->h != s->h) {
    if (k->tex) SDL_DestroyTexture(k->tex);
    if (k->wtex) SDL_DestroyTexture(k->wtex);
    k->tex = k->wtex = NULL;
  }
  k->w = s->w;
  k->h = s->h;
  redraw = true;
}
static void send_ev(Mach *k, uint64_t e) {
  if (!k->shm || k->ended) return;
  uint32_t head = k->shm->in_head, tail = __atomic_load_n(&k->shm->in_tail, __ATOMIC_ACQUIRE);
  if (head - tail >= WLAN_RING) return;                 /* (it is not taking them: drop) */
  k->shm->ev[head % WLAN_RING] = e;
  __atomic_store_n(&k->shm->in_head, head + 1, __ATOMIC_RELEASE);
}
static void send_bytes(Mach *k, const char *s) { for (; *s; s++) send_ev(k, wlan_ev(WLAN_KEY, (uint8_t)*s)); }
/* The address and the name the switch gave the machine (what was asked for
 * until the machine says). */
static int lan_n(const Mach *k) {
  uint32_t n = k->shm ? __atomic_load_n(&k->shm->lan_n, __ATOMIC_ACQUIRE) : 0;
  return n ? (int)n : k->n;
}
static const char *lan_name(const Mach *k) {
  static char b[40];
  if (!k->shm || !__atomic_load_n(&k->shm->lan_n, __ATOMIC_ACQUIRE)) return k->name;
  snprintf(b, sizeof b, "%.35s", k->shm->lan_name);
  return b;
}
static bool halted(const Mach *k) { return k->ended || (k->shm && (k->shm->flags & WLAN_HALTED)); }

/* ------------------------------------------------------------ text */
static SDL_Texture *make_atlas(SDL_Renderer *r) {
  SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, FONT_COUNT * 8, 16, 32, SDL_PIXELFORMAT_RGBA32);
  if (!s) return NULL;
  uint32_t *px = (uint32_t *)s->pixels;
  for (int c = 0; c < FONT_COUNT; c++)
    for (int y = 0; y < 16; y++)
      for (int x = 0; x < 8; x++)
        px[y * (s->pitch / 4) + c * 8 + x] = (font_body[c][y] >> (7 - x) & 1) ? 0xffffffffu : 0;
  SDL_Texture *t = SDL_CreateTextureFromSurface(r, s);
  SDL_FreeSurface(s);
  if (t) { SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND); SDL_SetTextureScaleMode(t, SDL_ScaleModeNearest); }
  return t;
}
static int text_w(const char *s) { return (int)strlen(s) * 8 * ts; }
static void text(int x, int y, const char *s, uint32_t rgb) {
  SDL_SetTextureColorMod(atlas, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb);
  for (; *s; s++, x += 8 * ts) {
    int c = (uint8_t)*s;
    if (c < FONT_FIRST || c >= FONT_FIRST + FONT_COUNT) c = '?';
    SDL_Rect a = {(c - FONT_FIRST) * 8, 0, 8, 16}, b = {x, y, 8 * ts, 16 * ts};
    SDL_RenderCopy(ren, atlas, &a, &b);
  }
}
static void fill(SDL_Rect r, uint32_t rgb) {
  SDL_SetRenderDrawColor(ren, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb, 255);
  SDL_RenderFillRect(ren, &r);
}
static void frame_rect(SDL_Rect r, int t, uint32_t rgb) {
  fill((SDL_Rect){r.x - t, r.y - t, r.w + 2 * t, t}, rgb);
  fill((SDL_Rect){r.x - t, r.y + r.h, r.w + 2 * t, t}, rgb);
  fill((SDL_Rect){r.x - t, r.y, t, r.h}, rgb);
  fill((SDL_Rect){r.x + r.w, r.y, t, r.h}, rgb);
}

/* ------------------------------------------------------------ the tiles */
#define C_BG 0x14161a
#define C_BAR 0x1e2128
#define C_STRIP 0x262a33
#define C_FOCUS 0x3d7eff
#define C_TEXT 0xd8dce4
#define C_DIM 0x8a919e
#define C_BTN 0x343946
#define C_ON 0x2e5fc2

static int bar_h(void) { return (16 + 12) * ts; }
static int strip_h(void) { return (16 + 6) * ts; }
static int gap(void) { return 8 * ts; }
static int fbw(int i) { return m[i].w ? (int)m[i].w : 1280; }
static int fbh(int i) { return m[i].h ? (int)m[i].h : 800; }

/* The scale (output pixels per framebuffer pixel) Fit gives for these tiles in
 * cols columns. */
static double fit_scale(int count, int cols, int W, int H, int fw, int fh) {
  int rows = (count + cols - 1) / cols;
  double cw = (double)(W - gap() * (cols + 1)) / cols, ch = (double)(H - gap() * (rows + 1)) / rows - strip_h();
  if (cw <= 0 || ch <= 0) return 0.01;
  double s = cw / fw < ch / fh ? cw / fw : ch / fh;
  return s > 0.01 ? s : 0.01;
}
/* The scale the tiles are drawn at now. */
static double cur_scale(int *cols_out) {
  int count = maxed >= 0 ? 1 : nm, W = ow, H = oh - bar_h(), fw = fbw(maxed >= 0 ? maxed : 0), fh = fbh(maxed >= 0 ? maxed : 0);
  if (zoom == 0) {
    double best = 0;
    int bc = 1;
    for (int c = 1; c <= count; c++) {
      double s = fit_scale(count, c, W, H, fw, fh);
      if (s > best) { best = s; bc = c; }
    }
    *cols_out = bc;
    return best;
  }
  double s = zoom * ds;
  int c = (int)((W - gap()) / (fw * s + gap()));
  *cols_out = c < 1 ? 1 : c > count ? count : c;
  return s;
}
static void layout(void) {
  int cols;
  double s = cur_scale(&cols);
  int count = maxed >= 0 ? 1 : nm, rows = (count + cols - 1) / cols;
  int fw = fbw(maxed >= 0 ? maxed : 0), fh = fbh(maxed >= 0 ? maxed : 0);
  int tw = (int)lround(fw * s), th = (int)lround(fh * s);
  int cw = cols * (tw + gap()) + gap(), ch = rows * (th + strip_h() + gap()) + gap(), W = ow, H = oh - bar_h();
  int mx = cw > W ? cw - W : 0, my = ch > H ? ch - H : 0;
  if (sx > mx) sx = mx;
  if (sy > my) sy = my;
  if (sx < 0) sx = 0;
  if (sy < 0) sy = 0;
  int x0 = cw < W ? (W - cw) / 2 : -sx, y0 = bar_h() + (ch < H ? (H - ch) / 2 : -sy);
  for (int i = 0; i < nm; i++) m[i].shown = false;
  for (int j = 0; j < count; j++) {
    int i = maxed >= 0 ? maxed : j, c = j % cols, r = j / cols;
    int x = x0 + gap() + c * (tw + gap()), y = y0 + gap() + r * (th + strip_h() + gap());
    m[i].strip = (SDL_Rect){x, y, tw, strip_h()};
    m[i].pic = (SDL_Rect){x, y + strip_h(), tw, th};
    m[i].shown = true;
  }
}
/* A texture's scale mode for drawing it s times its size: crisp at whole
 * multiples, smooth otherwise. */
static void scale_mode(SDL_Texture *t, double s) {
  double f = s - floor(s + 1e-6);
  SDL_SetTextureScaleMode(t, s >= 1 - 1e-6 && (f < 1e-3 || f > 1 - 1e-3) ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
}
static bool update_tex(SDL_Renderer *r, SDL_Texture **t, Mach *k, bool force) {
  if (!k->shm) return false;
  uint32_t seq = __atomic_load_n(&k->shm->seq, __ATOMIC_ACQUIRE);
  if (!*t) {
    *t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING, (int)k->w, (int)k->h);
    force = true;
  }
  if (!*t || (!force && seq == k->seq)) return false;
  SDL_UpdateTexture(*t, NULL, (uint8_t *)k->shm + WLAN_PIX, (int)k->w * 4);
  return true;
}
static double shown_pct(void) {
  int c;
  return cur_scale(&c) / ds * 100;
}
static double slider_pos(double z) { return log(z / 0.10) / log(40.0); }   /* 10%..400%, logarithmic */
static double slider_zoom(double p) {
  double z = 0.10 * pow(40.0, p < 0 ? 0 : p > 1 ? 1 : p);
  z = round(z * 100) / 100;
  return fabs(z - 1) < 0.04 ? 1 : z;                    /* (100% is easy to land on) */
}
static void button(SDL_Rect *r, int x, int y, const char *label, bool on) {
  int pad = 6 * ts;
  *r = (SDL_Rect){x, y, text_w(label) + 2 * pad, 20 * ts};
  fill(*r, on ? C_ON : C_BTN);
  text(x + pad, y + 2 * ts, label, C_TEXT);
}
static void draw_bar(void) {
  fill((SDL_Rect){0, 0, ow, bar_h()}, C_BAR);
  char b[160];
  int run = 0;
  for (int i = 0; i < nm; i++) run += !halted(&m[i]);
  snprintf(b, sizeof b, "Strata LAN  %d of %d running  switch 127.0.0.1:%u%s", run, nm, port, uplink ? "  NAT" : "");
  int y = 4 * ts;
  text(8 * ts, y + 2 * ts, b, C_DIM);
  /* from the right: 100%  Fit  [+]  slider  [-]  73%  Tiles/Windows */
  int x = ow - 8 * ts;
  char pct[32];
  snprintf(pct, sizeof pct, "%s%.0f%%", zoom == 0 ? "fit " : "", shown_pct());
  SDL_Rect tmp;
  button(&tmp, 0, -1000, "100%", false); x -= tmp.w; button(&r_100, x, y, "100%", zoom == 1);
  button(&tmp, 0, -1000, "Fit", false); x -= tmp.w + 4 * ts; button(&r_fit, x, y, "Fit", zoom == 0);
  button(&tmp, 0, -1000, "+", false); x -= tmp.w + 8 * ts; button(&r_plus, x, y, "+", false);
  int tw = 160 * ts;
  x -= tw + 6 * ts;
  r_track = (SDL_Rect){x, y, tw, 20 * ts};
  fill((SDL_Rect){x, y + 9 * ts, tw, 2 * ts}, C_BTN);
  double p = slider_pos(zoom == 0 ? shown_pct() / 100 : zoom);
  int kx = x + (int)lround(p * (tw - 8 * ts));
  fill((SDL_Rect){x + (int)lround(slider_pos(1) * (tw - 8 * ts)) + 3 * ts, y + 5 * ts, 2 * ts, 10 * ts}, C_DIM); /* 100% */
  fill((SDL_Rect){kx, y + 2 * ts, 8 * ts, 16 * ts}, zoom == 0 ? C_DIM : C_FOCUS);
  button(&tmp, 0, -1000, "-", false); x -= tmp.w + 6 * ts; button(&r_minus, x, y, "-", false);
  x -= text_w(pct) + 10 * ts;
  text(x, y + 2 * ts, pct, C_TEXT);
  button(&tmp, 0, -1000, "Windows", false); x -= tmp.w + 16 * ts; button(&r_windows, x, y, "Windows", windows_mode);
  button(&tmp, 0, -1000, "Tiles", false); x -= tmp.w; button(&r_tiles, x, y, "Tiles", !windows_mode);
}
static void draw_tiles(void) {
  SDL_GetRendererOutputSize(ren, &ow, &oh);
  int ww, wh;
  SDL_GetWindowSize(win, &ww, &wh);
  ds = ww > 0 ? (double)ow / ww : 1;
  ts = ds >= 1.5 ? 2 : 1;
  layout();
  fill((SDL_Rect){0, 0, ow, oh}, C_BG);
  int cols;
  double s = cur_scale(&cols);
  for (int i = 0; i < nm; i++) {
    Mach *k = &m[i];
    if (!k->shown) continue;
    bool f = i == focus;
    fill(k->strip, f ? C_FOCUS : C_STRIP);
    SDL_RenderSetClipRect(ren, &k->strip);
    char b[96];
    snprintf(b, sizeof b, "%d %s  10.0.0.%d  %s", i + 1, lan_name(k), lan_n(k), k->rtl ? "rtl" : "emu");
    text(k->strip.x + 6 * ts, k->strip.y + 3 * ts, b, C_TEXT);
    const char *st = k->ended ? "halted" : !k->shm ? "starting" : halted(k) ? "halted" : "running";
    text(k->strip.x + k->strip.w - text_w(st) - 6 * ts, k->strip.y + 3 * ts, st, f ? C_TEXT : C_DIM);
    SDL_RenderSetClipRect(ren, NULL);
    if (k->tex) {
      scale_mode(k->tex, s);
      SDL_RenderCopy(ren, k->tex, NULL, &k->pic);
      if (halted(k)) {
        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 140);
        SDL_RenderFillRect(ren, &k->pic);
        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
      }
    } else fill(k->pic, 0);
    if (f) frame_rect(k->pic, 2 * ts, C_FOCUS);
  }
  draw_bar();
}
static void draw(void) {
  if (!windows_mode) {
    for (int i = 0; i < nm; i++) update_tex(ren, &m[i].tex, &m[i], true);
    draw_tiles();
    SDL_RenderPresent(ren);
    return;
  }
  for (int i = 0; i < nm; i++) {
    Mach *k = &m[i];
    if (!k->win) continue;
    update_tex(k->wren, &k->wtex, k, true);
    SDL_SetRenderDrawColor(k->wren, 0, 0, 0, 255);
    SDL_RenderClear(k->wren);
    if (k->wtex) {
      int w, h;
      SDL_GetRendererOutputSize(k->wren, &w, &h);
      double s = (double)w / k->w < (double)h / k->h ? (double)w / k->w : (double)h / k->h;
      SDL_Rect r = {(w - (int)(k->w * s)) / 2, (h - (int)(k->h * s)) / 2, (int)(k->w * s), (int)(k->h * s)};
      scale_mode(k->wtex, s);
      SDL_RenderCopy(k->wren, k->wtex, NULL, &r);
    }
    SDL_RenderPresent(k->wren);
  }
}

/* ------------------------------------------------------------ windows mode */
static void title(Mach *k) {
  if (!k->win) return;
  char t[160];
  int w, h;
  SDL_GetWindowSize(k->win, &w, &h);
  snprintf(t, sizeof t, "%s  10.0.0.%d  %s  %.0f%%%s", lan_name(k), lan_n(k), k->rtl ? "rtl" : "emu", k->w ? 100.0 * w / k->w : 100.0,
           halted(k) ? "  halted" : "");
  SDL_SetWindowTitle(k->win, t);
}
static void window_zoom(Mach *k, double z) {
  if (!k->win || !k->w) return;
  k->wzoom = z;
  SDL_SetWindowSize(k->win, (int)lround(k->w * z), (int)lround(k->h * z));
  title(k);
}
static void set_mode(bool w) {
  if (w == windows_mode) return;
  windows_mode = w;
  if (w) {
    SDL_Rect u;
    SDL_GetDisplayUsableBounds(0, &u);
    int cols = 1;
    while (cols * cols < nm) cols++;
    int rows = (nm + cols - 1) / cols;
    for (int i = 0; i < nm; i++) {
      Mach *k = &m[i];
      int fw = fbw(i), fh = fbh(i);
      double z = zoom ? zoom : fmin((double)u.w / cols / fw, (double)(u.h - 40 * rows) / rows / fh);
      if (z > 1 && !zoom) z = 1;
      k->wzoom = z;
      k->win = SDL_CreateWindow(k->name, u.x + (i % cols) * u.w / cols, u.y + (i / cols) * u.h / rows, (int)lround(fw * z),
                                (int)lround(fh * z), SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
      k->wren = k->win ? SDL_CreateRenderer(k->win, -1, 0) : NULL;
      k->wtex = NULL;
      title(k);
    }
    SDL_HideWindow(win);
    if (m[focus].win) SDL_RaiseWindow(m[focus].win);
  } else {
    for (int i = 0; i < nm; i++) {
      Mach *k = &m[i];
      if (k->wtex) SDL_DestroyTexture(k->wtex);
      if (k->wren) SDL_DestroyRenderer(k->wren);
      if (k->win) SDL_DestroyWindow(k->win);
      k->wtex = NULL; k->wren = NULL; k->win = NULL;
    }
    SDL_ShowWindow(win);
    SDL_RaiseWindow(win);
  }
  redraw = true;
}
static int mach_of_window(Uint32 id) {
  for (int i = 0; i < nm; i++) if (m[i].win && SDL_GetWindowID(m[i].win) == id) return i;
  return -1;
}

/* ------------------------------------------------------------ zoom */
static void set_zoom(double z) {
  /* keep the focused tile where it is on the screen, as far as can be */
  zoom = z;
  redraw = true;
}
static void zoom_step(int dir) {
  if (windows_mode) {
    Mach *k = &m[focus];
    double z = k->wzoom ? k->wzoom : 1;
    int i = 0;
    while (i < NSTEPS - 1 && steps[i] < z - 1e-3) i++;
    i = dir > 0 ? (fabs(steps[i] - z) < 1e-3 ? i + 1 : i) : i - 1;
    window_zoom(k, steps[i < 0 ? 0 : i >= NSTEPS ? NSTEPS - 1 : i]);
    return;
  }
  double z = zoom ? zoom : shown_pct() / 100;
  int i;
  if (dir > 0) { for (i = 0; i < NSTEPS - 1 && steps[i] <= z + 1e-3; i++) {} }
  else { for (i = NSTEPS - 1; i > 0 && steps[i] >= z - 1e-3; i--) {} }
  set_zoom(steps[i]);
}

/* ------------------------------------------------------------ input */
static bool mod_down(Uint16 mod) { return (mod & KMOD_GUI) || ((mod & KMOD_CTRL) && (mod & KMOD_SHIFT)); }

/* A key's bytes, as the simulator's own window sends them (common/display.h). */
static void key_bytes(Mach *k, const char *s, bool alt) {
  char b[24];
  size_t n = strlen(s);
  if (alt && n == 1) snprintf(b, sizeof b, "\x1b[27;3;%d~", *s == '\n' ? 13 : (uint8_t)*s);
  else if (alt && n == 3 && s[0] == 0x1b && s[1] == '[') snprintf(b, sizeof b, "\x1b[1;3%c", s[2]);
  else if (alt && n == 4 && s[0] == 0x1b && s[1] == '[' && s[3] == '~') snprintf(b, sizeof b, "\x1b[%c;3~", s[2]);
  else snprintf(b, sizeof b, "%s", s);
  send_bytes(k, b);
}
static void key_to_machine(Mach *k, const SDL_KeyboardEvent *e) {
  SDL_Keycode sym = e->keysym.sym;
  Uint16 mod = e->keysym.mod;
  bool ctrl = mod & KMOD_CTRL, alt = mod & KMOD_ALT, shift = mod & KMOD_SHIFT;
  const char *seq = NULL;
  switch (sym) {
  case SDLK_RETURN: case SDLK_KP_ENTER: seq = "\n"; break;
  case SDLK_BACKSPACE: seq = "\x7f"; break;
  case SDLK_TAB: seq = "\t"; break;
  case SDLK_ESCAPE: seq = "\x1b"; break;
  case SDLK_UP: seq = "\x1b[A"; break;
  case SDLK_DOWN: seq = "\x1b[B"; break;
  case SDLK_RIGHT: seq = "\x1b[C"; break;
  case SDLK_LEFT: seq = "\x1b[D"; break;
  case SDLK_HOME: seq = "\x1b[H"; break;
  case SDLK_END: seq = "\x1b[F"; break;
  case SDLK_DELETE: seq = "\x1b[3~"; break;
  case SDLK_PAGEUP: seq = "\x1b[5~"; break;
  case SDLK_PAGEDOWN: seq = "\x1b[6~"; break;
  case SDLK_INSERT: seq = "\x1b[2~"; break;
  case SDLK_F1: seq = "\x1b[11~"; break;
  case SDLK_F2: seq = "\x1b[12~"; break;
  case SDLK_F3: seq = "\x1b[13~"; break;
  case SDLK_F4: seq = "\x1b[14~"; break;
  case SDLK_F5: seq = "\x1b[15~"; break;
  case SDLK_F6: seq = "\x1b[17~"; break;
  case SDLK_F7: seq = "\x1b[18~"; break;
  case SDLK_F8: seq = "\x1b[19~"; break;
  case SDLK_F9: seq = "\x1b[20~"; break;
  case SDLK_F10: seq = "\x1b[21~"; break;
  default: break;
  }
  if (seq) { key_bytes(k, seq, alt); return; }
  if (ctrl && sym >= SDLK_a && sym <= SDLK_z) {
    if (sym == SDLK_c) { send_ev(k, wlan_ev(WLAN_BREAK, 0)); return; }
    char b[2] = {(char)(sym - SDLK_a + 1), 0};
    key_bytes(k, b, alt);
    return;
  }
  if (alt && !ctrl && sym >= 32 && sym < 127) {
    static const char plain[] = "`1234567890-=[]\\;',./", shifted[] = "~!@#$%^&*()_+{}|:\"<>?";
    char ch = (char)sym;
    bool caps = (mod & KMOD_CAPS) != 0;
    if (ch >= 'a' && ch <= 'z') { if (shift != caps) ch = (char)(ch - 'a' + 'A'); }
    else if (shift) { const char *p = strchr(plain, ch); if (p) ch = shifted[p - plain]; }
    char b[2] = {ch, 0};
    key_bytes(k, b, true);
  }
}
static void set_focus(int i) {
  if (i < 0 || i >= nm) return;
  focus = i;
  if (windows_mode && m[i].win) SDL_RaiseWindow(m[i].win);
  redraw = true;
}
/* The viewer's own keys (MOD+...): true if it was one. */
static bool viewer_key(const SDL_KeyboardEvent *e) {
  if (!mod_down(e->keysym.mod)) return false;
  SDL_Keycode s = e->keysym.sym;
  if (s == SDLK_EQUALS || s == SDLK_PLUS || s == SDLK_KP_PLUS) zoom_step(1);
  else if (s == SDLK_MINUS || s == SDLK_KP_MINUS) zoom_step(-1);
  else if (s == SDLK_0) { if (windows_mode) window_zoom(&m[focus], 1); else set_zoom(zoom == 0 ? 1 : 0); }
  else if (s >= SDLK_1 && s <= SDLK_9) set_focus((int)(s - SDLK_1));
  else if (s == SDLK_LEFTBRACKET) set_focus((focus + nm - 1) % nm);
  else if (s == SDLK_RIGHTBRACKET) set_focus((focus + 1) % nm);
  else if (s == SDLK_RETURN) { maxed = maxed >= 0 ? -1 : focus; sx = sy = 0; redraw = true; }
  else if (s == SDLK_t) set_mode(!windows_mode);
  else if (s == SDLK_r) { if (halted(&m[focus])) { if (m[focus].pid) kill(m[focus].pid, SIGTERM); launch(&m[focus]); } }
  else if (s == SDLK_q) quitting = true;
  else return false;
  return true;
}
/* The tile (picture) at output pixel (x, y), and the framebuffer pixel there. */
static int tile_at(int x, int y, int *fx, int *fy) {
  for (int i = 0; i < nm; i++) {
    SDL_Rect *r = &m[i].pic;
    if (!m[i].shown || x < r->x || y < r->y || x >= r->x + r->w || y >= r->y + r->h) continue;
    *fx = (int)((int64_t)(x - r->x) * fbw(i) / r->w);
    *fy = (int)((int64_t)(y - r->y) * fbh(i) / r->h);
    return i;
  }
  return -1;
}
static int strip_at(int x, int y) {
  for (int i = 0; i < nm; i++) {
    SDL_Rect *r = &m[i].strip;
    if (m[i].shown && x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h) return i;
  }
  return -1;
}
static bool in(SDL_Rect r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
static void cursor_for(int i) { SDL_ShowCursor(i >= 0 && m[i].shm && (m[i].shm->flags & WLAN_PTR_USED) ? SDL_DISABLE : SDL_ENABLE); }
static void pointer_over(int i) {
  if (i == over) return;
  if (over >= 0) send_ev(&m[over], wlan_ev(WLAN_ENTER, 0));
  if (i >= 0) send_ev(&m[i], wlan_ev(WLAN_ENTER, 1));
  over = i;
  cursor_for(i);
}
static int btn_of(Uint8 b) { return b == SDL_BUTTON_LEFT ? 0 : b == SDL_BUTTON_RIGHT ? 1 : b == SDL_BUTTON_MIDDLE ? 2 : -1; }
static void slider_at(int x) {
  double p = (double)(x - r_track.x - 4 * ts) / (r_track.w - 8 * ts);
  set_zoom(slider_zoom(p));
}

static void tiles_event(SDL_Event *e) {
  int x, y, fx, fy, i;
  switch (e->type) {
  case SDL_MOUSEMOTION:
    x = (int)(e->motion.x * ds); y = (int)(e->motion.y * ds);
    if (dragging_slider) { slider_at(x); break; }
    i = pressed_on >= 0 ? pressed_on : tile_at(x, y, &fx, &fy);
    if (pressed_on >= 0) {                              /* (a drag stays with its machine) */
      SDL_Rect *r = &m[i].pic;
      fx = (int)((int64_t)(x - r->x) * fbw(i) / (r->w ? r->w : 1));
      fy = (int)((int64_t)(y - r->y) * fbh(i) / (r->h ? r->h : 1));
      fx = fx < 0 ? 0 : fx >= fbw(i) ? fbw(i) - 1 : fx;
      fy = fy < 0 ? 0 : fy >= fbh(i) ? fbh(i) - 1 : fy;
    }
    pointer_over(i);
    if (i >= 0) send_ev(&m[i], wlan_ev(WLAN_MOVE, wlan_xy(fx, fy)));
    break;
  case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
    bool down = e->type == SDL_MOUSEBUTTONDOWN;
    x = (int)(e->button.x * ds); y = (int)(e->button.y * ds);
    if (!down && dragging_slider) { dragging_slider = false; break; }
    if (down && y < bar_h()) {
      if (in(r_windows, x, y)) set_mode(true);
      else if (in(r_tiles, x, y)) set_mode(false);
      else if (in(r_minus, x, y)) zoom_step(-1);
      else if (in(r_plus, x, y)) zoom_step(1);
      else if (in(r_fit, x, y)) set_zoom(0);
      else if (in(r_100, x, y)) set_zoom(1);
      else if (in(r_track, x, y)) { dragging_slider = true; slider_at(x); }
      break;
    }
    i = pressed_on >= 0 && !down ? pressed_on : tile_at(x, y, &fx, &fy);
    if (i >= 0) {
      SDL_Rect *r = &m[i].pic;
      fx = (int)((int64_t)(x - r->x) * fbw(i) / (r->w ? r->w : 1));
      fy = (int)((int64_t)(y - r->y) * fbh(i) / (r->h ? r->h : 1));
      fx = fx < 0 ? 0 : fx >= fbw(i) ? fbw(i) - 1 : fx;
      fy = fy < 0 ? 0 : fy >= fbh(i) ? fbh(i) - 1 : fy;
      int b = btn_of(e->button.button);
      if (down && i != focus) set_focus(i);
      if (b >= 0) send_ev(&m[i], wlan_ev(WLAN_BUTTON, wlan_xy(fx, fy) | (uint64_t)b << 32 | (uint64_t)down << 40));
      pressed_on = down ? i : -1;
      break;
    }
    pressed_on = -1;
    int s = down ? strip_at(x, y) : -1;
    if (s >= 0) {
      uint32_t t = SDL_GetTicks();
      if (s == last_strip_m && t - last_strip_click < 400) { maxed = maxed >= 0 ? -1 : s; sx = sy = 0; }
      last_strip_click = t;
      last_strip_m = s;
      set_focus(s);
    }
    break;
  }
  case SDL_MOUSEWHEEL: {
    int f = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1, wy = f * e->wheel.y, wx = f * e->wheel.x;
    Uint16 mod = SDL_GetModState();
    int mx, my;
    SDL_GetMouseState(&mx, &my);
    x = (int)(mx * ds); y = (int)(my * ds);
    if (mod_down(mod) || (mod & KMOD_CTRL)) { if (wy) zoom_step(wy > 0 ? 1 : -1); break; }
    i = (mod & KMOD_SHIFT) ? -1 : tile_at(x, y, &fx, &fy);
    if (i >= 0) { send_ev(&m[i], wlan_ev(WLAN_WHEEL, (uint64_t)(uint16_t)wy | (uint64_t)(uint16_t)wx << 16)); break; }
    sy -= wy * 40 * ts;
    sx -= wx * 40 * ts;
    redraw = true;
    break;
  }
  case SDL_WINDOWEVENT:
    if (e->window.event == SDL_WINDOWEVENT_LEAVE) pointer_over(-1);
    redraw = true;
    break;
  default: break;
  }
}
static void windows_event(SDL_Event *e) {
  Uint32 id = e->type == SDL_WINDOWEVENT ? e->window.windowID : e->type == SDL_MOUSEMOTION ? e->motion.windowID
            : e->type == SDL_MOUSEWHEEL ? e->wheel.windowID : e->button.windowID;
  int i = mach_of_window(id);
  if (i < 0) return;
  Mach *k = &m[i];
  if (e->type == SDL_WINDOWEVENT) {
    if (e->window.event == SDL_WINDOWEVENT_CLOSE) { set_mode(false); return; }
    if (e->window.event == SDL_WINDOWEVENT_FOCUS_GAINED) focus = i;
    if (e->window.event == SDL_WINDOWEVENT_ENTER) pointer_over(i);
    if (e->window.event == SDL_WINDOWEVENT_LEAVE) pointer_over(-1);
    if (e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) title(k);
    redraw = true;
    return;
  }
  int w, h, ox, oy;
  SDL_GetWindowSize(k->win, &w, &h);
  if (e->type == SDL_MOUSEWHEEL) {
    int f = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1 : 1;
    if (mod_down(SDL_GetModState()) || (SDL_GetModState() & KMOD_CTRL)) { if (e->wheel.y) zoom_step(f * e->wheel.y > 0 ? 1 : -1); return; }
    send_ev(k, wlan_ev(WLAN_WHEEL, (uint64_t)(uint16_t)(f * e->wheel.y) | (uint64_t)(uint16_t)(f * e->wheel.x) << 16));
    return;
  }
  ox = e->type == SDL_MOUSEMOTION ? e->motion.x : e->button.x;
  oy = e->type == SDL_MOUSEMOTION ? e->motion.y : e->button.y;
  double s = (double)w / k->w < (double)h / k->h ? (double)w / k->w : (double)h / k->h;
  int px = (int)((ox - (w - k->w * s) / 2) / s), py = (int)((oy - (h - k->h * s) / 2) / s);
  px = px < 0 ? 0 : px >= (int)k->w ? (int)k->w - 1 : px;
  py = py < 0 ? 0 : py >= (int)k->h ? (int)k->h - 1 : py;
  if (e->type == SDL_MOUSEMOTION) send_ev(k, wlan_ev(WLAN_MOVE, wlan_xy(px, py)));
  else {
    int b = btn_of(e->button.button);
    if (b >= 0) send_ev(k, wlan_ev(WLAN_BUTTON, wlan_xy(px, py) | (uint64_t)b << 32 | (uint64_t)(e->type == SDL_MOUSEBUTTONDOWN) << 40));
  }
}
static void event(SDL_Event *e) {
  switch (e->type) {
  case SDL_QUIT: quitting = true; return;
  case SDL_KEYDOWN:
    if (viewer_key(&e->key)) return;
    if (!(e->key.keysym.mod & KMOD_GUI)) key_to_machine(&m[focus], &e->key);
    return;
  case SDL_TEXTINPUT:
    if (SDL_GetModState() & (KMOD_CTRL | KMOD_ALT | KMOD_GUI)) return;
    send_bytes(&m[focus], e->text.text);
    return;
  case SDL_WINDOWEVENT:
    if (e->window.windowID == SDL_GetWindowID(win)) {
      if (e->window.event == SDL_WINDOWEVENT_CLOSE) quitting = true;
      else tiles_event(e);
    } else windows_event(e);
    return;
  case SDL_MOUSEMOTION: case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: case SDL_MOUSEWHEEL: {
    Uint32 id = e->type == SDL_MOUSEMOTION ? e->motion.windowID : e->type == SDL_MOUSEWHEEL ? e->wheel.windowID : e->button.windowID;
    if (!windows_mode && (id == SDL_GetWindowID(win) || script_mode)) tiles_event(e);
    else if (windows_mode) windows_event(e);
    return;
  }
  default: return;
  }
}

/* ------------------------------------------------------------ the machines' lives */
static void reap(void) {
  for (;;) {
    int st;
    pid_t p = waitpid(-1, &st, WNOHANG);
    if (p <= 0) return;
    for (int i = 0; i < nm; i++)
      if (m[i].pid == p) { m[i].pid = 0; m[i].ended = true; m[i].status = st; redraw = true; if (m[i].win) title(&m[i]); }
  }
}
static void shutdown_all(void) {
  for (int i = 0; i < nm; i++) send_ev(&m[i], wlan_ev(WLAN_QUIT, 0));
  uint64_t end = now_ms() + 3000;
  for (;;) {
    reap();
    bool any = false;
    for (int i = 0; i < nm; i++) any |= m[i].pid != 0;
    if (!any || now_ms() > end) break;
    usleep(20000);
  }
  for (int i = 0; i < nm; i++) if (m[i].pid) kill(m[i].pid, SIGTERM);
  reap();
}

/* ------------------------------------------------------------ the script (-T) */
static void ppm_of(const char *path, const uint8_t *bgrx, int w, int h, int pitch, bool rgba) {
  FILE *f = fopen(path, "wb");
  if (!f) die("cannot write %s", path);
  fprintf(f, "P6\n%d %d\n255\n", w, h);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      const uint8_t *p = bgrx + y * pitch + x * 4;
      uint8_t rgb[3] = {rgba ? p[0] : p[2], p[1], rgba ? p[2] : p[0]};
      fwrite(rgb, 1, 3, f);
    }
  fclose(f);
}
static int by_name(const char *n) {
  for (int i = 0; i < nm; i++) if (!strcmp(m[i].name, n)) return i;
  die("no machine %s", n);
  return -1;
}
static bool console_has(Mach *k, const char *s) {
  FILE *f = fopen(k->con, "r");
  if (!f) return false;
  static char buf[1 << 20];
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = 0;
  return strstr(buf, s) != NULL;
}
static void unescape(char *s) {
  char *o = s;
  for (; *s; s++) {
    if (*s != '\\' || !s[1]) { *o++ = *s; continue; }
    s++;
    *o++ = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s;
  }
  *o = 0;
}
static uint64_t script_until;   /* a wait in progress */
static char script_wait_for[256];
static int script_wait_m = -1;
static void push_mouse(Uint32 type, int i, int fx, int fy) {
  SDL_Rect *r = &m[i].pic;
  SDL_Event e;
  memset(&e, 0, sizeof e);
  /* the window point whose output pixel is over (fx, fy) of the picture */
  int x = (int)((r->x + (fx + 0.5) * r->w / fbw(i)) / ds), y = (int)((r->y + (fy + 0.5) * r->h / fbh(i)) / ds);
  e.type = type;
  if (type == SDL_MOUSEMOTION) { e.motion.windowID = SDL_GetWindowID(win); e.motion.x = x; e.motion.y = y; }
  else { e.button.windowID = SDL_GetWindowID(win); e.button.button = SDL_BUTTON_LEFT; e.button.x = x; e.button.y = y;
         e.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED; e.button.clicks = 1; }
  event(&e);
}
/* One step of the script; false once it has ended. */
static bool script_step(void) {
  uint64_t t = now_ms();
  if (script_until) {
    if (script_wait_m >= 0) {
      if (console_has(&m[script_wait_m], script_wait_for)) { script_until = 0; script_wait_m = -1; }
      else if (t > script_until) { fprintf(stderr, "strata-wlan: script: %s never printed \"%s\"\n", m[script_wait_m].name, script_wait_for); exit(1); }
      return true;
    }
    if (t < script_until) return true;
    script_until = 0;
  }
  char line[1024];
  if (!fgets(line, sizeof line, script)) return false;
  line[strcspn(line, "\n")] = 0;
  char cmd[32] = "", a[512] = "", b[512] = "";
  int x, y;
  if (sscanf(line, "%31s", cmd) != 1 || cmd[0] == '#') return true;
  const char *rest = line + strlen(cmd);
  while (*rest == ' ') rest++;
  if (!strcmp(cmd, "wait")) script_until = t + (uint64_t)(atof(rest) * 1000);
  else if (!strcmp(cmd, "waitfor") && sscanf(rest, "%511s", a) == 1) {
    script_wait_m = by_name(a);
    const char *s = rest + strlen(a);
    while (*s == ' ') s++;
    snprintf(script_wait_for, sizeof script_wait_for, "%s", s);
    unescape(script_wait_for);
    script_until = t + 120000;
  } else if (!strcmp(cmd, "focus") && sscanf(rest, "%511s", a) == 1) set_focus(by_name(a));
  else if (!strcmp(cmd, "type")) {
    snprintf(a, sizeof a, "%s", rest);
    unescape(a);
    for (char *p = a; *p; p++) {                         /* through the viewer's event handler, as typed keys come */
      SDL_Event e;
      memset(&e, 0, sizeof e);
      if (*p == '\n' || *p == '\t') {
        e.type = SDL_KEYDOWN;
        e.key.keysym.sym = *p == '\n' ? SDLK_RETURN : SDLK_TAB;
      } else {
        e.type = SDL_TEXTINPUT;
        e.text.text[0] = *p;
      }
      event(&e);
    }
  } else if (!strcmp(cmd, "break")) { send_ev(&m[focus], wlan_ev(WLAN_BREAK, 0)); /* Ctrl-C for the machine in focus */
  } else if (!strcmp(cmd, "click") && sscanf(rest, "%511s %d %d", a, &x, &y) == 3) {
    int i = by_name(a);
    push_mouse(SDL_MOUSEMOTION, i, x, y);
    push_mouse(SDL_MOUSEBUTTONDOWN, i, x, y);
    push_mouse(SDL_MOUSEBUTTONUP, i, x, y);
  } else if (!strcmp(cmd, "zoom")) set_zoom(!strcmp(rest, "fit") ? 0 : atof(rest) / 100);
  else if (!strcmp(cmd, "mode")) set_mode(!strcmp(rest, "windows"));
  else if (!strcmp(cmd, "max")) { maxed = maxed >= 0 ? -1 : focus; redraw = true; }
  else if (!strcmp(cmd, "snap")) {
    draw();
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_RGBA32);
    if (!s || SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_RGBA32, s->pixels, s->pitch)) die("cannot read the window: %s", SDL_GetError());
    ppm_of(rest, (uint8_t *)s->pixels, ow, oh, s->pitch, true);
    SDL_FreeSurface(s);
  } else if (!strcmp(cmd, "frame") && sscanf(rest, "%511s %511s", a, b) == 2) {
    Mach *k = &m[by_name(a)];
    if (!k->shm) die("%s has no picture yet", a);
    ppm_of(b, (uint8_t *)k->shm + WLAN_PIX, (int)k->w, (int)k->h, (int)k->w * 4, false);
  } else if (!strcmp(cmd, "tiles")) {
    FILE *f = fopen(rest, "w");
    if (!f) die("cannot write %s", rest);
    for (int i = 0; i < nm; i++) if (m[i].shown) fprintf(f, "%s %d %d %d %d\n", m[i].name, m[i].pic.x, m[i].pic.y, m[i].pic.w, m[i].pic.h);
    fclose(f);
  } else if (!strcmp(cmd, "quit")) { quitting = true; return false; }
  else die("script: what is \"%s\"?", line);
  return true;
}

/* ------------------------------------------------------------ main */
int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  snprintf(bin, sizeof bin, "%s", argv[0]);
  char *sl = strrchr(bin, '/');
  if (sl) *sl = 0; else snprintf(bin, sizeof bin, ".");
  snprintf(dir, sizeof dir, "%s/wlan", bin);
  snprintf(disk, sizeof disk, "%s/disk-wlan.img", bin);
  snprintf(rom, sizeof rom, "%s/bootrom.stx", bin);
  const char *scr = NULL;
  for (int i = 1; i < argc; i++) {
    const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
    if (!strcmp(a, "-u")) uplink = true;
    else if (!strcmp(a, "-r")) rtl0 = true;
    else if (!strcmp(a, "-f")) fresh = true;
    else if (!strcmp(a, "-k")) keep_disks = true;
    else if (!strcmp(a, "-w")) windows_mode = true;
    else if (v && !strcmp(a, "-n")) { nm = atoi(v); i++; }
    else if (v && !strcmp(a, "-z")) { zoom = !strcmp(v, "fit") ? 0 : atof(v) / 100; i++; }
    else if (v && !strcmp(a, "-p")) { port = (unsigned)atoi(v); i++; }
    else if (v && !strcmp(a, "-c")) { cores = (unsigned)atoi(v); i++; }
    else if (v && !strcmp(a, "-d")) { snprintf(disk, sizeof disk, "%s", v); i++; }
    else if (v && !strcmp(a, "-o")) { snprintf(dir, sizeof dir, "%s", v); i++; }
    else if (v && !strcmp(a, "-T")) { scr = v; i++; }
    else {
      fprintf(stderr, "usage: strata-wlan [-n N] [-u] [-r] [-f | -k] [-w] [-z fit|PERCENT] [-p PORT] [-c CORES] [-d DISK] [-o DIR] [-T SCRIPT]\n");
      return 2;
    }
  }
  if (nm < 1 || nm > MAXM || !port || port > 65535 || zoom < 0 || (zoom && (zoom < 0.1 || zoom > 4))) die("%s", "bad arguments");
  bool want_windows = windows_mode;
  windows_mode = false;
  if (scr && !(script = fopen(scr, "r"))) die("cannot read %s", scr);
  script_mode = scr != NULL;
  mkdir(dir, 0755);
  if (access(rom, R_OK)) die("no boot ROM at %s (make all os)", rom);
  if (access(disk, R_OK)) die("no disk at %s (make os, or -d DISK)", disk);
  start_switch();
  for (int i = 0; i < nm; i++) {
    Mach *k = &m[i];
    if (i < NGREEK) k->name = names[i];
    else {                                              /* after omega: m25 .. m60 */
      static char more[MAXM][8];
      snprintf(more[i], sizeof more[i], "m%d", i + 1);
      k->name = more[i];
    }
    k->n = i + 1;
    k->rtl = rtl0 && i == 0;
    snprintf(k->img, sizeof k->img, "%s/%s.img", dir, k->name);
    snprintf(k->fb, sizeof k->fb, "%s/%s.fb", dir, k->name);
    snprintf(k->con, sizeof k->con, "%s/%s.console", dir, k->name);
    launch(k);
    usleep(30000);                                      /* (they join in order: alpha first) */
  }
  if (SDL_Init(SDL_INIT_VIDEO) != 0) die("no window: %s", SDL_GetError());
  SDL_Rect u = {0, 0, 1600, 1000};
  SDL_GetDisplayUsableBounds(0, &u);
  int W = u.w * 9 / 10, H = u.h * 9 / 10;
  win = SDL_CreateWindow("Strata LAN", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, W, H,
                         SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
  if (!win) die("no window: %s", SDL_GetError());
  ren = SDL_CreateRenderer(win, -1, 0);
  if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
  if (!ren || !(atlas = make_atlas(ren))) die("no renderer: %s", SDL_GetError());
  SDL_GetRendererOutputSize(ren, &ow, &oh);
  SDL_StartTextInput();
  if (want_windows) set_mode(true);
  fprintf(stderr, "strata-wlan: %d machines; their disks, displays and consoles in %s\n", nm, dir);
  uint64_t last = 0;
  while (!quitting) {
    SDL_Event e;
    if (SDL_WaitEventTimeout(&e, 15)) {
      event(&e);
      while (SDL_PollEvent(&e)) event(&e);
    }
    reap();
    bool changed = redraw;
    for (int i = 0; i < nm; i++) {
      Mach *k = &m[i];
      try_map(k);
      if (!k->shm) continue;
      uint32_t s = __atomic_load_n(&k->shm->seq, __ATOMIC_ACQUIRE);
      if (s != k->seq) { k->seq = s; changed = true; }
    }
    uint64_t t = now_ms();
    if (changed || t - last > 500) {                    /* (now and then anyway: the strips' states) */
      draw();
      redraw = false;
      last = t;
      if (over >= 0) cursor_for(over);
    }
    if (script_mode && !script_step()) script_mode = false; /* (the end without quit: the user's from here) */
  }
  shutdown_all();
  if (windows_mode) set_mode(false);
  SDL_DestroyRenderer(ren);
  SDL_DestroyWindow(win);
  SDL_Quit();
  return 0;
}
