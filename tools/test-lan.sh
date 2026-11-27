#!/bin/sh
# Machines on a switch's LAN (-N lan, common/net.h; tools/strata-switch.c;
# doc/lan-proposal.md), at full speed (JIT, real time):
#
#  lan      three emulators. alpha (asking for 10.0.0.1) finds no switch and
#           starts one itself; beta (10.0.0.2) and gamma (the next free
#           number, 3) join it with nostart. By name only: beta pings
#           alpha.lan, sends a line through alpha's tcpecho and the motd to
#           alpha over TCP, pings gamma (a bare name); gamma sends a line
#           through tcpecho and a datagram to alpha; alpha sends a file to
#           gamma. The switch's own answers: switch.lan, a ping to it,
#           self.lan, a name nobody has, a connection to an address nobody
#           has (refused at once). Then gamma comes back, asking for no
#           number, and is 10.0.0.3 again (its name keeps its number).
#  lan-rtl  (-r) an emulator and the RTL simulator: the RTL machine pings
#           alpha.lan and sends a line through alpha's tcpecho.
#
# The checks look for each of those in the consoles.
#
#   tools/test-lan.sh [-r] build/bootrom.stx build/disk.img
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
b="$here/${BUILD:-build}"
n=${NCORES:-8}
rtl=0
if [ "${1:-}" = "-r" ]; then rtl=1; shift; fi
tmp=$(mktemp -d)
export TMPDIR="$tmp"                    # (where alpha's switch writes its log)
# (a range of its own: tools/test-lan-switch.py takes 50000..57499)
if [ $rtl -eq 0 ]; then p=$((57500 + $$ % 1000)); else p=$((58500 + $$ % 1000)); fi
cleanup() {
  pkill -f "strata-switch -a 127.0.0.1 -p $p " 2>/dev/null
  rm -rf "$tmp"
}
trap cleanup EXIT
fail=0
check() { # check FILE PATTERN what
  if ! grep -q -- "$2" "$1"; then echo "  missing in $(basename "$1" .out): $3"; fail=1; fi
}
emu() { # emu NAME LANOPTS SECONDS [SIM...]: a machine on the LAN, its console in NAME.out
  name=$1 opts=$2 secs=$3
  shift 3
  [ -e "$tmp/$name.img" ] || cp "$disk" "$tmp/$name.img"
  if [ $# -eq 0 ]; then set -- "$b/strata-emu" -c "$n"; fi
  perl -e 'alarm shift; exec @ARGV' "$secs" "$@" -g none -N "lan:127.0.0.1:$p,name=$name$opts" -d "$tmp/$name.img" \
    -i "$tmp/$name.txt" "$rom" >"$tmp/$name.out" 2>&1
}
joined() { # joined FILE: the machine has its welcome, within 20 s
  i=0
  while [ $i -lt 200 ]; do
    grep -q '^-N lan: [a-z]*, 10\.0\.0\.' "$1" 2>/dev/null && return 0
    grep -q '^-N lan: no switch' "$1" 2>/dev/null && return 1
    sleep 0.1; i=$((i + 1))
  done
  return 1
}
rom=$1 disk=$2

if [ $rtl -eq 1 ]; then
  cat >"$tmp/alpha.txt" <<'EOF'
net &
tcpecho 7 1
sleep 2
EOF
  cat >"$tmp/rtl.txt" <<'EOF'
ping -c 2 alpha.lan
echo hello from the rtl | nc alpha.lan 7
EOF
  emu alpha ",ip=1" 900 &
  pa=$!
  joined "$tmp/alpha.out" || { echo "  alpha never joined"; fail=1; }
  emu rtl ",nostart" 900 "$b/strata-rtl" -T virtual &    # (virtual time: the RTL is slow; no sleep in its script)
  pr=$!
  wait $pa; ea=$?
  wait $pr; er=$?
  check "$tmp/rtl.out" '^-N lan: rtl, 10.0.0.2' "the RTL machine's welcome"
  check "$tmp/rtl.out" '^64 bytes from 10.0.0.1: seq=1 ' "the RTL machine's ping replies"
  check "$tmp/rtl.out" '^hello from the rtl$' "the line echoed through alpha's tcpecho"
  check "$tmp/alpha.out" 'all cores halted' "alpha halted"
  check "$tmp/rtl.out" 'all cores halted' "the RTL machine halted"
  [ $ea -eq 0 ] && [ $er -eq 0 ] || { echo "  exit status: alpha $ea, rtl $er"; fail=1; }
  if [ $fail -eq 0 ]; then
    printf '%-14s OK    the emulator and the RTL on one LAN: ping, TCP by name\n' lan-rtl
  else
    printf '%-14s FAIL\n' lan-rtl
    for m in alpha rtl; do echo "---- $m"; tail -25 "$tmp/$m.out"; done
  fi
  exit $fail
fi

cat >"$tmp/alpha.txt" <<'EOF'
net &
tcpecho 7 2 &
nc -l 5001
echo go | nc gamma.lan 5009
nc -u -l 5003
cat /doc/about | nc gamma.lan 5002
host self.lan
EOF
cat >"$tmp/beta.txt" <<'EOF'
net &
sleep 2
ping -c 3 alpha.lan
echo hello from beta | nc alpha.lan 7
cat /doc/motd | nc alpha.lan 5001
ping -c 1 gamma
host switch.lan
ping -c 1 switch.lan
host nobody.lan
echo nobody | nc 10.0.0.40 80
EOF
cat >"$tmp/gamma.txt" <<'EOF'
net &
sleep 3
echo hello from gamma | nc alpha.lan 7
nc -l 5009
sleep 1
echo hello over udp | nc -u alpha.lan 5003
nc -l 5002
EOF
emu alpha ",ip=1" 300 &
pa=$!
joined "$tmp/alpha.out" || { echo "  alpha never joined"; fail=1; }
emu beta ",ip=2,nostart" 300 &
pb=$!
joined "$tmp/beta.out" || { echo "  beta never joined"; fail=1; }
emu gamma ",nostart" 300 &
pg=$!
wait $pa; ea=$?
wait $pb; eb=$?
wait $pg; eg=$?
# gamma again: the same name, no number asked for
cat >"$tmp/gamma.txt" <<'EOF'
net &
host self.lan
EOF
mv "$tmp/gamma.out" "$tmp/gamma1.out"
emu gamma ",nostart" 120; eg2=$?

check "$tmp/alpha.out" '^-N lan: started a switch on 127.0.0.1' "alpha started the switch"
check "$tmp/alpha.out" '^-N lan: alpha, 10.0.0.1,' "alpha's welcome"
check "$tmp/beta.out" '^-N lan: beta, 10.0.0.2,' "beta's welcome"
check "$tmp/gamma1.out" '^-N lan: gamma, 10.0.0.3,' "gamma's welcome"
check "$tmp/beta.out" '^PING alpha.lan (10.0.0.1)' "alpha.lan, by name"
check "$tmp/beta.out" '^64 bytes from 10.0.0.1: seq=1 ' "beta's ping replies"
check "$tmp/beta.out" '^--- alpha.lan: 3 sent, [123] received' "beta's ping summary"
check "$tmp/beta.out" '^hello from beta$' "beta's line through tcpecho"
check "$tmp/gamma1.out" '^hello from gamma$' "gamma's line through tcpecho"
check "$tmp/alpha.out" 'Welcome to StrataOS' "the motd from beta over TCP"
check "$tmp/beta.out" '^64 bytes from 10.0.0.3: seq=1 ' "beta's ping to gamma (a bare name)"
check "$tmp/gamma1.out" '^go$' "alpha's go to gamma"
check "$tmp/alpha.out" '^from 10.0.0.3:[0-9]*: hello over udp' "gamma's datagram"
check "$tmp/gamma1.out" "$(head -1 "$here/os/files/about")" "the file from alpha over TCP"
check "$tmp/beta.out" '^switch.lan has address 10.0.0.62' "switch.lan"
check "$tmp/beta.out" '^64 bytes from 10.0.0.62: seq=1 ' "a ping to the switch"
check "$tmp/beta.out" 'nobody.lan' "a name nobody has"
check "$tmp/beta.out" '^nc: failed: -1' "a connection to an address nobody has: refused"
check "$tmp/alpha.out" '^self.lan has address 10.0.0.1' "alpha's self.lan"
check "$tmp/gamma.out" '^-N lan: gamma, 10.0.0.3,' "gamma back at its number"
check "$tmp/gamma.out" '^self.lan has address 10.0.0.3' "gamma's self.lan"
for m in alpha beta gamma1 gamma; do check "$tmp/$m.out" 'all cores halted' "$m halted"; done
[ $ea -eq 0 ] && [ $eb -eq 0 ] && [ $eg -eq 0 ] && [ $eg2 -eq 0 ] ||
  { echo "  exit status: alpha $ea, beta $eb, gamma $eg, gamma again $eg2"; fail=1; }
if [ $fail -eq 0 ]; then
  printf '%-14s OK    three machines on a switch: ping, TCP, UDP by name; the switch'"'"'s answers; a number kept\n' lan
else
  printf '%-14s FAIL\n' lan
  for m in alpha beta gamma1 gamma; do echo "---- $m"; tail -25 "$tmp/$m.out"; done
  echo "---- the switch's log"; cat "$tmp/strata-switch-$p.log"
fi
exit $fail
