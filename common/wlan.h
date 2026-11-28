/* Strata prototype: a machine's display shared with a viewer (the
 * simulators' -g shm:PATH, common/display.h; the viewer is tools/strata-wlan.c).
 * Header-only, no dependencies, C and C++.
 *
 * PATH is a file both map. The machine creates it: a header (WlanShm), then at
 * WLAN_PIX the framebuffer's scanned-out part as the window would show it
 * (w x h pixels, 4 bytes each: B, G, R, unused). The machine copies the live
 * framebuffer there when it changed (at most every host_scan_us, and at once
 * on PRESENT), then increments seq (release); the viewer repaints when seq
 * moves (acquire). The viewer writes input events into the ring at in_head;
 * the machine takes them from in_tail. Each side writes only its own index.
 *
 * An event is a u64: its kind in bits 56..63, and
 *   WLAN_KEY     a console byte in bits 0..7 (as the window's keyboard sends
 *                it: common/display.h)
 *   WLAN_BREAK   Ctrl-C (the break key)
 *   WLAN_MOVE    the pointer at x = bits 0..15, y = bits 16..31 (framebuffer
 *                pixels)
 *   WLAN_BUTTON  the same position, button bits 32..39 (0 left, 1 right,
 *                2 middle), bit 40 set when pressed
 *   WLAN_WHEEL   dy in bits 0..15, dx in bits 16..31 (signed)
 *   WLAN_ENTER   bit 0: the pointer is over the machine's picture or not
 *   WLAN_QUIT    the viewer is closing: the machine ends its run as if its
 *                window had been closed */
#ifndef STRATA_WLAN_H
#define STRATA_WLAN_H

#include <stdint.h>

#define WLAN_MAGIC "STRWLAN1"
#define WLAN_RING 4096u
#define WLAN_PIX 36864u               /* where the pixels start (after the header and the ring) */

enum { WLAN_KEY = 1, WLAN_BREAK, WLAN_MOVE, WLAN_BUTTON, WLAN_WHEEL, WLAN_ENTER, WLAN_QUIT };
enum { WLAN_HALTED = 1, WLAN_PTR_USED = 2 };  /* flags */

typedef struct {
  char magic[8];                      /* WLAN_MAGIC once the machine has set it all up */
  uint32_t w, h;                      /* the framebuffer's geometry */
  uint32_t seq;                       /* frames copied so far */
  uint32_t flags;                     /* WLAN_HALTED: the machine's run has ended; WLAN_PTR_USED: the
                                         guest reads the pointer (it draws its own cursor) */
  uint32_t pid;                       /* the machine's process */
  uint32_t in_head, in_tail;          /* the event ring: written at head by the viewer, read at tail */
  uint32_t lan_n;                     /* on a switch's LAN (-N lan): the host number it gave (0: none) */
  char lan_name[36];                  /* ... and the name (the one asked for, or with -2, ...) */
  uint32_t pad[5];
  uint64_t ev[WLAN_RING];
} WlanShm;

static inline uint64_t wlan_ev(unsigned kind, uint64_t v) { return (uint64_t)kind << 56 | (v & 0x00ffffffffffffffull); }
static inline uint64_t wlan_xy(int x, int y) { return (uint64_t)(uint16_t)x | (uint64_t)(uint16_t)y << 16; }
static inline uint64_t wlan_file_size(uint32_t w, uint32_t h) { return WLAN_PIX + (uint64_t)w * h * 4; }

#endif
