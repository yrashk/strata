#!/bin/sh
# A LAN of StrataOS machines on this computer (doc/lan-proposal.md): a switch
# (build/strata-switch) and N machines on it, named alpha, beta, gamma, ...
# Each has a disk of its own, build/lan/NAME.img, made from build/disk-lan.img (its
# network server started at boot, so every machine answers at once) the
# first time and kept, so a machine keeps its files from one run to the next
# (-f: fresh disks). With tmux, each machine gets a window of the tmux session
# `strata-lan` (Ctrl-B N for the next one; Ctrl-B D leaves them running);
# without it, the command lines are printed, one per terminal.
#
#   tools/lan.sh [-n N] [-u] [-r] [-w] [-f | -k] [-p PORT] [-c CORES]
#     -n N     machines (default 3, at most 60: alpha .. omega, then m25 .. m60)
#     -u       the switch's NAT uplink: the machines reach the real network
#              (10.0.2.2 is this computer; only when this starts the switch)
#     -r       the first machine is the RTL simulator (slow: about half a
#              minute to the prompt), the others the emulator
#     -w       a window (the framebuffer) for each machine; else console only
#     -f       fresh disks
#     -k       keep each machine's disk even when build/disk-lan.img has
#              changed since it was copied (without -f or -k a new one is
#              copied then: the OS was rebuilt)
#     -p PORT  the switch's port (default 8766: the default of -N lan and of
#              the play page)
#     -c N     the emulator's cores (default 12, as make boot)
#
# alpha is 10.0.0.1, beta 10.0.0.2, ... At each prompt, e.g. `ping beta.lan`
# (the first network command starts the network server; `net &` does it
# alone), `tcpecho 7 &` on one and `echo hi | nc alpha.lan 7` on another,
# `httpd &` and `nc alpha.lan 80`. `make lan N=3` runs this.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
b="$here/${BUILD:-build}"
n=3; up=""; rtl=0; win=0; fresh=0; keep=0; port=8766; cores=12
while [ $# -gt 0 ]; do
  case $1 in
    -n) n=$2; shift ;;
    -u) up="-n" ;;
    -r) rtl=1 ;;
    -w) win=1 ;;
    -f) fresh=1 ;;
    -k) keep=1 ;;
    -p) port=$2; shift ;;
    -c) cores=$2; shift ;;
    *) sed -n '2,29p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
  esac
  shift
done
[ "$n" -ge 1 ] && [ "$n" -le 60 ] || { echo "lan.sh: -n is 1..60 (the switch's numbers)" >&2; exit 2; }
for f in strata-emu strata-switch bootrom.stx disk-lan.img; do
  [ -e "$b/$f" ] || { echo "lan.sh: $b/$f is missing (make all os)" >&2; exit 1; }
done
[ $rtl -eq 0 ] || [ -x "$b/strata-rtl" ] || { echo "lan.sh: $b/strata-rtl is missing" >&2; exit 1; }
names="alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu nu xi omicron pi rho sigma tau upsilon phi chi psi omega"
i=25; while [ $i -le 60 ]; do names="$names m$i"; i=$((i + 1)); done
mkdir -p "$b/lan"

# the switch, unless one already listens there (it stays until stopped:
# pkill -f "strata-switch -a 127.0.0.1 -p $port")
if ! (exec 3<>"/dev/tcp/127.0.0.1/$port") 2>/dev/null && ! nc -z 127.0.0.1 "$port" 2>/dev/null; then
  nohup "$b/strata-switch" -a 127.0.0.1 -p "$port" $up >"$b/lan/switch.log" 2>&1 &
  echo "lan.sh: a switch on 127.0.0.1:$port (log: $b/lan/switch.log; pages: ws://127.0.0.1:$port/)"
  sleep 0.3
else
  echo "lan.sh: using the switch already on 127.0.0.1:$port"
fi

g="-g none"; [ $win -eq 0 ] || g=""
cmds=""
i=0
for name in $names; do
  [ $i -lt "$n" ] || break
  img="$b/lan/$name.img"
  stamp=$(cksum <"$b/disk-lan.img")          # (what its disk was copied from)
  if [ $fresh -eq 1 ] || [ ! -e "$img" ] ||
     { [ $keep -eq 0 ] && [ "$(cat "$img.src" 2>/dev/null)" != "$stamp" ]; }; then
    [ -e "$img" ] && [ $fresh -eq 0 ] && echo "lan.sh: $name: a fresh disk (build/disk-lan.img changed since; -k keeps old disks)"
    cp "$b/disk-lan.img" "$img"
    echo "$stamp" >"$img.src"
  fi
  if [ $i -eq 0 ] && [ $rtl -eq 1 ]; then sim="$b/strata-rtl -T virtual"; else sim="$b/strata-emu -c $cores"; fi
  cmd="$sim $g -N lan:127.0.0.1:$port,name=$name,ip=$((i + 1)) -d $img $b/bootrom.stx"
  cmds="$cmds$name	$cmd
"
  i=$((i + 1))
done

if command -v tmux >/dev/null 2>&1 && [ -t 1 ]; then
  s=strata-lan
  tmux kill-session -t "$s" 2>/dev/null || true
  first=1
  printf '%s' "$cmds" | while IFS='	' read -r name cmd; do
    if [ $first -eq 1 ]; then tmux new-session -d -s "$s" -n "$name" "$cmd; echo '[$name stopped: Enter]'; read x"; first=0
    else tmux new-window -t "$s" -n "$name" "$cmd; echo '[$name stopped: Enter]'; read x"; fi
  done
  if [ -n "${TMUX:-}" ]; then exec tmux switch-client -t "$s"; else exec tmux attach -t "$s"; fi
fi
echo "lan.sh: run each in a terminal of its own:"
printf '%s' "$cmds" | while IFS='	' read -r name cmd; do echo "  $cmd"; done
