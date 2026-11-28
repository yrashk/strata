#!/bin/sh
# strata-wlan (tools/strata-wlan.c): two emulators in one window, with no
# screen (SDL's dummy video driver), driven by its script (-T):
#  - keys go only to the machine with the focus: alpha gets `ws` (and draws
#    the window server), beta a line it echoes;
#  - a click on beta's picture gives beta the focus: what is typed next shows
#    in beta's console, not alpha's;
#  - the picture: at 50% alpha's tile is alpha's own frame, scaled (compared
#    with the frame halved, within a small error), and not beta's;
#  - the layout: Fit puts both tiles in the window, 50% makes each tile 640
#    pixels wide, `max` shows only the focused machine (beta), larger; a window per
#    machine and back;
#  - both machines are on the LAN: beta pings alpha.lan.
# Skipped without SDL2 (no strata-wlan) or python3.
#
#   tools/test-wlan.sh build/bootrom.stx build/disk.img
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
b="$here/${BUILD:-build}"
[ -x "$b/strata-wlan" ] || { printf '%-14s SKIP  (no build/strata-wlan: needs SDL2)\n' wlan; exit 0; }
command -v python3 >/dev/null 2>&1 || { printf '%-14s SKIP  (needs python3)\n' wlan; exit 0; }
tmp=$(mktemp -d)
p=$((60000 + $$ % 1000))                # (a range of its own)
cleanup() {
  pkill -f "strata-switch -a 127.0.0.1 -p $p " 2>/dev/null
  rm -rf "$tmp"
}
trap cleanup EXIT
cat >"$tmp/script" <<EOF
waitfor alpha strata\$
waitfor beta strata\$
zoom fit
tiles $tmp/fit.txt
focus alpha
type net &\\n
waitfor alpha link up
type ws\\n
focus beta
type echo typed-into-beta\\n
waitfor beta typed-into-beta
wait 3
zoom 50
wait 0.5
tiles $tmp/half.txt
snap $tmp/half.ppm
frame alpha $tmp/alpha.ppm
frame beta $tmp/beta.ppm
focus alpha
click beta 20 20
type echo clicked-into-beta\\n
waitfor beta clicked-into-beta
type ping -c 2 alpha.lan\\n
waitfor beta 2 received
max
wait 0.3
tiles $tmp/max.txt
max
mode windows
wait 0.5
mode tiles
wait 0.3
quit
EOF
SDL_VIDEODRIVER=dummy perl -e 'alarm 240; exec @ARGV' "$b/strata-wlan" -n 2 -p "$p" -o "$tmp" -f -d "$2" \
  -T "$tmp/script" >"$tmp/wlan.out" 2>&1
e=$?
fail=0
[ $e -eq 0 ] || { echo "  strata-wlan's exit status: $e"; fail=1; }
python3 - "$tmp" <<'PY' || fail=1
import sys, os
t = sys.argv[1]
bad = []
def ppm(path):
    d = open(path, "rb").read()
    parts = d.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]
def tiles(name):
    r = {}
    for l in open(os.path.join(t, name)):
        n, x, y, w, h = l.split()
        r[n] = tuple(map(int, (x, y, w, h)))
    return r
con = {n: open(os.path.join(t, n + ".console"), errors="replace").read() for n in ("alpha", "beta")}
if "typed-into-beta" not in con["beta"]: bad.append("beta did not get the keys typed with its focus")
if "typed-into-beta" in con["alpha"] or "clicked-into-beta" in con["alpha"]: bad.append("alpha got keys meant for beta")
if "clicked-into-beta" not in con["beta"]: bad.append("a click on beta did not give it the focus")
if "--- alpha.lan: 2 sent, 2 received" not in con["beta"]: bad.append("beta did not reach alpha.lan")
fit, half, mx = tiles("fit.txt"), tiles("half.txt"), tiles("max.txt")
sw, sh, snap = ppm(os.path.join(t, "half.ppm"))
for n, (x, y, w, h) in fit.items():
    if x < 0 or y < 0 or x + w > sw or y + h > sh: bad.append("Fit: %s's tile is not all in the window" % n)
if sorted(fit) != ["alpha", "beta"]: bad.append("Fit: the tiles are %s" % sorted(fit))
if half.get("alpha", (0, 0, 0, 0))[2:] != (640, 400): bad.append("50%%: alpha's tile is %s, not 640 x 400" % (half.get("alpha"),))
if list(mx) != ["beta"] or mx["beta"][2] <= fit["beta"][2]: bad.append("max: %s (Fit was %s)" % (mx, fit)) # (beta: the click gave it the focus)
# alpha's tile at 50% against its frame halved (2 x 2 averages), and against beta's
fw, fh, fa = ppm(os.path.join(t, "alpha.ppm"))
_, _, fb = ppm(os.path.join(t, "beta.ppm"))
x0, y0, w, h = half["alpha"]
def diff(frame):
    tot = cnt = 0
    for y in range(0, h, 4):
        if y0 + y >= sh: break
        for x in range(0, w, 4):
            if x0 + x >= sw or x0 + x < 0: continue
            o = ((y0 + y) * sw + x0 + x) * 3
            for c in range(3):
                s = 0
                for dy in (0, 1):
                    for dx in (0, 1):
                        s += frame[((2 * y + dy) * fw + 2 * x + dx) * 3 + c]
                tot += abs(snap[o + c] - s / 4)
                cnt += 1
    return tot / max(cnt, 1)
da, db = diff(fa), diff(fb)
lit = sum(1 for i in range(0, len(fa), 3 * 97) if fa[i] or fa[i + 1] or fa[i + 2])
if lit < 100: bad.append("alpha's frame is (nearly) empty: the window server did not draw")
if da > 6: bad.append("alpha's tile differs from its frame halved (mean error %.1f)" % da)
if db < da + 5: bad.append("alpha's tile is as like beta's frame (%.1f) as its own (%.1f)" % (db, da))
for b_ in bad: print("  " + b_)
print("  (tile against frame: %.2f, against beta's: %.2f)" % (da, db)) if bad else None
sys.exit(1 if bad else 0)
PY
if [ $fail -eq 0 ]; then
  printf '%-14s OK    two machines in one window: keys and clicks to the right one, the picture, zoom, max, windows\n' wlan
else
  printf '%-14s FAIL\n' wlan
  echo "---- strata-wlan"; cat "$tmp/wlan.out"
  for m in alpha beta; do echo "---- $m"; tail -15 "$tmp/$m.console"; done
fi
exit $fail
