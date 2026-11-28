#!/bin/sh
# StrataOS messages between machines (os/servers/swarm.s, doc/swarm-proposal.md):
# three emulators on a switch's LAN. alpha and beta boot from disk-lan.img
# (rc: net, swarm; /etc/exports: fs ro, swarm, hello); gamma from the ordinary
# disk, starting swarm by hand: it has no /etc/exports, so it serves nothing.
# On beta, `greetd &` is a server with no `-s` (its image says so: "SERV"
# after "SYS2") that registers "hello", and `greetd greeter-of-the-whole-lan &`
# one under a name of 24 bytes, the most a name has (beta's own `greet -n` asks
# it first). From alpha:
#   - a custom server on another machine: `greet @beta alpha` (beta's console
#     says it greeted, for the pid of beta's swarm), and the long name through
#     swarm: `greet @beta -n greeter-of-the-whole-lan alpha`;
#   - another machine's files: `at beta ls /etc`, `at beta cat /etc/exports`
#     (the ordinary ls and cat, their c2 swarm's: SPAWN mode bit 3), `rcat beta
#     /doc/motd` (fs requests spelled out), and `at beta touch /x` refused
#     (beta's files are read-only to the LAN);
#   - another machine's processes: `on beta ps` (greetd and swarm among
#     beta's processes, ps a child of swarm there), `on beta seq 3`, an exit
#     status carried back (`on beta cat /nonexistent`; echo $?);
#   - standard input to the far program (`echo ... | on beta cat`, `on beta
#     wc < FILE`, the same count as here);
#   - a program only beta has (`fseq`, beta's copy of seq): `at beta fseq 7`
#     reads it from beta's disk, runs it here and deletes the copy;
#   - no orphans: `on beta spin &` killed here; within the 15 s lease beta's
#     swarm kills spin there (beta's ps before and after); (%3: rc started net
#     and swarm as jobs 1 and 2)
#   - Forth's words for every other machine of the LAN (lang/forth/lan.fs):
#     `everywhere ps` (beta's processes come back; gamma refuses), and
#     `everywhere& spin 2 y` (started on beta, whose console shows it; not
#     on gamma);
#   - the same from Stratalk (lang/stratalk/kernel/Net.st): Lan others,
#     Lan everywhere: (each machine's output), Lan startEverywhere:;
#   - connections to far swarms close when unused (2 s): none is left;
#   - refusals: gamma exports nothing (-5), a machine that does not exist (-4).
# The checks look for each of those in the consoles.
#
#   tools/test-swarm.sh build/bootrom.stx build/disk.img
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
b="$here/${BUILD:-build}"
tmp=$(mktemp -d)
p=$((62000 + $$ % 1000))                # (a range of its own)
"$b/strata-switch" -a 127.0.0.1 -p "$p" 2>"$tmp/switch.log" &
ps_=$!
trap 'kill $ps_ 2>/dev/null; wait $ps_ 2>/dev/null; rm -rf "$tmp"' EXIT
fail=0
check() { # check FILE PATTERN what
  if ! grep -q -- "$2" "$1"; then echo "  missing in $(basename "$1" .out): $3" | tee -a "$tmp/missing"; fail=1; fi
}
cp "$b/disk-lan.img" "$tmp/alpha.img"; cp "$b/disk-lan.img" "$tmp/beta.img"; cp "$2" "$tmp/gamma.img"
printf 'cp /bin/seq /bin/fseq\nsleep 2\ngreetd &\ngreetd greeter-of-the-whole-lan &\nsleep 1\ngreet -n greeter-of-the-whole-lan beta\nsleep 80\n' >"$tmp/beta.txt"
printf 'net &\nswarm &\nsleep 80\n' >"$tmp/gamma.txt"
cat >"$tmp/alpha.txt" <<'EOF'
sleep 6
greet @beta alpha
greet @beta -n greeter-of-the-whole-lan alpha
at beta ls /etc
at beta cat /etc/exports
rcat beta /doc/motd
at beta touch /x
echo touch: $?
on beta ps
on beta seq 3
on beta cat /nonexistent
echo on: $?
echo hi there | on beta cat
wc < /doc/about
on beta wc < /doc/about
at beta fseq 7
echo at-fseq: $?
ls /
on beta spin &
sleep 3
echo --spin-there
on beta ps
kill %3
sleep 20
echo --lease-over
on beta ps
echo --end
forth
everywhere ps
everywhere& spin 2 y
bye
stratalk
Lan others
Lan everywhere: 'seq 2'
Lan startEverywhere: 'spin 2 w'
Smalltalk quit
greet @gamma alpha
greet @nobody alpha
sleep 3
echo --idle
netstat
EOF
run() { # run NAME LANOPTS
  perl -e 'alarm 170; exec @ARGV' "$b/strata-emu" -c 12 -g none -N "lan:127.0.0.1:$p,name=$1$2,nostart" \
    -d "$tmp/$1.img" -i "$tmp/$1.txt" "$b/bootrom.stx" >"$tmp/$1.out" 2>&1
}
sleep 0.3
run beta ",ip=2" &
pb=$!
run gamma ",ip=3" &
pg=$!
run alpha ",ip=1"
ea=$?
wait $pb $pg
check "$tmp/alpha.out" 'swarm: port 5640, exporting: fs (ro) swarm hello greeter-of-the-whole-lan' "alpha's swarm and its exports"
check "$tmp/beta.out" '^greetd: serving "hello"' "beta's greetd, a server without -s"
check "$tmp/beta.out" '^greetd: serving "greeter-of-the-whole-lan"' "beta's greetd under a 24-byte name"
check "$tmp/beta.out" '^hello, beta: greeting 1 from greetd' "greet -n greeter-of-the-whole-lan on beta: a long name looked up"
check "$tmp/alpha.out" '^hello, alpha: greeting 2 from greetd' "greet @beta -n greeter-of-the-whole-lan: a long name through swarm"
check "$tmp/alpha.out" '^hello, alpha: greeting 1 from greetd' "greet @beta: the custom server on beta answered"
check "$tmp/beta.out" '^greetd: greeted alpha for pid' "beta's console: the greeting, for beta's swarm"
check "$tmp/alpha.out" '^exports  *[0-9]' "at beta ls /etc: beta's files"
check "$tmp/alpha.out" '^fs ro$' "at beta cat /etc/exports"
check "$tmp/alpha.out" '^Welcome to StrataOS' "rcat beta /doc/motd"
check "$tmp/alpha.out" '^touch: [1-9]' "at beta touch /x refused (read-only)"
check "$tmp/alpha.out" 'greetd (server)' "on beta ps: beta's processes, greetd among them"
check "$tmp/alpha.out" 'swarm (server)' "on beta ps: beta's swarm"
check "$tmp/alpha.out" '^3$' "on beta seq 3"
check "$tmp/alpha.out" '^on: 1$' "on beta cat /nonexistent: its exit status, carried back"
check "$tmp/gamma.out" 'swarm: port 5640, exporting: nothing' "gamma's swarm, with no /etc/exports"
check "$tmp/alpha.out" '^greet: the far call failed: -5' "greet @gamma: gamma exports nothing"
check "$tmp/alpha.out" '^greet: the far call failed: -4' "greet @nobody: no such machine (nobody.lan)"
check "$tmp/alpha.out" '^hi there$' "echo hi there | on beta cat: standard input there"
wc=$(grep -A1 '^strata\$ wc < /doc/about' "$tmp/alpha.out" | tail -1)
[ -n "$wc" ] && [ "$(grep -cxF -- "$wc" "$tmp/alpha.out")" -ge 2 ] ||
  { echo "  on beta wc < /doc/about: not the count here ($wc)" | tee -a "$tmp/missing"; fail=1; }
check "$tmp/alpha.out" '^7$' "at beta fseq 7: a program only beta has"
check "$tmp/alpha.out" '^at-fseq: 0$' "at beta fseq: its exit status"
grep -q '\.at-' "$tmp/alpha.out" && { echo "  at left its copy (/.at-PID)" | tee -a "$tmp/missing"; fail=1; }
sed -n '/^--spin-there/,/^--lease-over/p' "$tmp/alpha.out" | grep -q ' spin' ||
  { echo "  on beta spin &: not among beta's processes" | tee -a "$tmp/missing"; fail=1; }
sed -n '/^--lease-over/,/^--end/p' "$tmp/alpha.out" | grep -q ' spin' &&
  { echo "  spin still runs on beta after its on was killed (the lease)" | tee -a "$tmp/missing"; fail=1; }
[ -n "${KEEP:-}" ] && cp "$tmp"/*.out "$KEEP"/   # (KEEP=DIR: the consoles, to read)
sed -n '/^--- beta$/,/^--- gamma$/p' "$tmp/alpha.out" | grep -q 'greetd (server)' ||
  { echo "  everywhere ps: no beta processes under --- beta" | tee -a "$tmp/missing"; fail=1; }
sed -n '/^--- gamma$/,$p' "$tmp/alpha.out" | grep -q '^on: cannot run it there: -5' ||
  { echo "  everywhere ps: gamma's refusal missing" | tee -a "$tmp/missing"; fail=1; }
check "$tmp/alpha.out" 'beta: started' "everywhere& spin 2 y: started on beta"
check "$tmp/alpha.out" 'gamma: not started' "everywhere& spin 2 y: not on gamma (it exports nothing)"
check "$tmp/beta.out" 'yy' "everywhere& spin 2 y: on beta's console"
check "$tmp/alpha.out" '^OrderedCollection (beta gamma)$' "Stratalk: Lan others"
check "$tmp/alpha.out" "^Dictionary ('beta'->'1" "Stratalk: Lan everywhere: 'seq 2' (beta's output)"
check "$tmp/alpha.out" "'gamma'->'on: cannot run it there: -5" "Stratalk: Lan everywhere: gamma's refusal"
check "$tmp/alpha.out" "^Dictionary ('beta'->true 'gamma'->false)" "Stratalk: Lan startEverywhere:"
check "$tmp/beta.out" 'ww' "Stratalk: Lan startEverywhere: 'spin 2 w' on beta's console"
sed -n '/^--idle/,$p' "$tmp/alpha.out" | grep -q ':5640 *ESTABLISHED' &&
  { echo "  a connection to a far swarm still open after 3 s unused (net's sockets are few)" | tee -a "$tmp/missing"; fail=1; }
[ $ea -eq 0 ] || { echo "  alpha's exit status: $ea"; fail=1; }
if [ $fail -eq 0 ]; then
  printf '%-14s OK    three machines: custom servers (no -s; a 24-byte name), files (at, rcat; ro), processes (on: output, input, status), a far-only program, the lease, everywhere (Forth, Stratalk), refusals\n' swarm
else
  printf '%-14s FAIL\n' swarm
  for m in alpha beta gamma; do echo "---- $m"; tail -45 "$tmp/$m.out"; done
  echo "---- what was missing"; cat "$tmp/missing"
fi
exit $fail
