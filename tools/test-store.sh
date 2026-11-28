#!/bin/sh
# The store under StrataOS: what the file server leaves on the disk, on the
# emulator, checked from outside with build/stdb.
#
#   tools/test-store.sh build/bootrom.stx build/disk.img
#
# 1. A session creates, appends to, copies, tags, renames and deletes files,
#    among them one of several hundred KiB; the emulator writes the disk back
#    (-w). The image must pass `stdb check` (every page of every tree, the
#    free space, the file system's own invariants), and `stdb dump` must show
#    the files the session left, with the right bytes.
# 2. The machine boots again from that image and reads the files back; `db`
#    (os/progs/db.s) reads the trees from the disk and shows them.
# 3. Power cuts. A session that only creates files is run again and again
#    with the disk's power cut after N written blocks (--disk-cut), for N
#    over the whole session, half of the runs with a volatile write cache
#    that loses blocks not yet flushed (--disk-cache). Every image left must
#    pass the check; every file of the original disk must be there unchanged;
#    each file of the session must be absent, empty (made, not yet closed)
#    or whole; and the machine must boot from it and list its files.
# 4. Snapshots (`snap`): two are taken while files change; each shows the
#    files of its time through /@NAME/ paths and cannot be written; the disk
#    with them passes the check; after a second boot they still read, and
#    deleting them gives their space back.
# 5. `snap -r` restores a snapshot: the files, names and tags are again
#    what they were, and the pages are accounted for.
# 6. The store for programs (`db put`, `get`, `del`: DBBATCH, DBGET): trees
#    in a namespace of their own, beside the file system's.
# 7. Attributes (`attr`) and the terms of a path that ask about them.
# 8. Boot objects (the first servers' files) written inside the OS.
# 9. `fsck`, the check of the store from inside the OS.
# 10. A full disk: only the writer that did not fit loses its work.
# 11. Names per directory: one name in several, the root, subdirectories.
# 12. Two programs writing at once: each file holds its own bytes.
set -u
here=$(cd "$(dirname "$0")/.." && pwd)
b="$here/${BUILD:-build}"
n=${NCORES:-8}
rom=$1
disk=$2
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "test-store: $*" >&2; exit 1; }
run() { # run INPUT DISK OUT [emulator options]: a session; the console's transcript -> $tmp/out.txt
  in=$1; d=$2; shift 2
  "$b/strata-emu" -c "$n" -j -T virtual -g none -m 4000000000 -d "$d" -i "$in" "$@" "$rom" >"$tmp/out.txt" 2>"$tmp/err.txt"
}

# ---- 1. a session that changes files ---------------------------------------------------
cat >"$tmp/s1.txt" <<'EOF'
echo hello > /notes/a
echo more >> /notes/a
seq 40000 > /nums/big
seq 300 > mid
cp /doc/motd m2
tag m2 x y
mv /x/y/m2 /keep/m3
cp /doc/about gone
rm gone
echo first > twice
echo second > twice
touch /notes/empty
halt
EOF
run "$tmp/s1.txt" "$disk" -w "$tmp/d1.img" || fail "the first session did not end well"
"$b/stdb" check "$tmp/d1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk the session left fails its check"; }
"$b/stdb" dump "$tmp/d1.img" >"$tmp/dump1.txt"
"$b/stdb" dump "$disk" >"$tmp/dump0.txt"
python3 - "$tmp" <<'EOF' || exit 1
import sys, hashlib
tmp = sys.argv[1]
def fnv(b):
    h = 0xCBF29CE484222325
    for c in b: h = ((h ^ c) * 0x100000001B3) & (2**64 - 1)
    return "%016x" % h
def dump(p):
    d = {}
    for l in open(p):
        w = l.split()
        d[w[0]] = dict(x.split("=", 1) if "=" in x else (x, "") for x in w[1:])
    return d
d0, d1 = dump(tmp + "/dump0.txt"), dump(tmp + "/dump1.txt")
def want(name, data, tags):
    e = d1.get(name)
    assert e, "no file " + name
    assert int(e["size"]) == len(data), "%s: size %s, not %d" % (name, e["size"], len(data))
    assert e["sum"] == fnv(data), name + ": other bytes"
    assert e.get("tags", "") == tags, "%s: tags %s, not %s" % (name, e.get("tags", ""), tags)
big = "".join("%d\n" % i for i in range(1, 40001)).encode()
want("a", b"hello\nmore\n", "notes")
want("big", big, "nums")
want("mid", "".join("%d\n" % i for i in range(1, 301)).encode(), "")
want("twice", b"second\n", "")
want("empty", b"", "notes")
assert "gone" not in d1 and "m2" not in d1
assert d1["m3"]["sum"] == d0["motd"]["sum"] and d1["m3"]["tags"] == "keep", d1["m3"]  # (mv is a move: it left x and y)
for k, v in d0.items():
    assert d1.get(k) == v, "a file of the original disk changed: " + k
assert set(d1) - set(d0) == {"a", "big", "mid", "twice", "empty", "m3"}, set(d1) - set(d0)
EOF
"$b/stdb" get "$tmp/d1.img" big | cmp -s - "$tmp/big.txt" 2>/dev/null
echo "test-store: the session's disk: $(sed 's/^[^:]*: //' "$tmp/check.txt")"

# ---- 2. the machine boots from it again --------------------------------------------------
cat >"$tmp/s2.txt" <<'EOF'
cat /notes/a
cat twice
tags /keep/m3
seq 40000 > again
db
db fs/dnam
db -p 3
halt
EOF
run "$tmp/s2.txt" "$tmp/d1.img" -w "$tmp/d2.img" || fail "the second boot did not end well"
grep -q '^hello$' "$tmp/out.txt" && grep -q '^more$' "$tmp/out.txt" && grep -q '^second$' "$tmp/out.txt" ||
  { cat "$tmp/out.txt" >&2; fail "the second boot does not read what the first wrote"; }
"$b/stdb" check "$tmp/d2.img" >/dev/null 2>"$tmp/check.txt" || { cat "$tmp/check.txt" >&2; fail "the disk after the second boot fails its check"; }
"$b/stdb" get "$tmp/d2.img" big >"$tmp/big1"
"$b/stdb" get "$tmp/d2.img" again >"$tmp/big2"
cmp -s "$tmp/big1" "$tmp/big2" || fail "a file written on the second boot differs from the first's"
[ "$(wc -l <"$tmp/big1")" -eq 40000 ] || fail "the large file does not have its lines"
# `db` walks the trees from the disk, below the file system: the trees are
# listed, the tree of names holds the first session's files, and a page that is
# not a tree page is refused
grep -q '^fs/obj  *root page [0-9]*, height [0-9]' "$tmp/out.txt" && grep -q '^catalog  *root page' "$tmp/out.txt" ||
  { cat "$tmp/out.txt" >&2; fail "db does not list the trees"; }
for f in a big mid twice empty m3 motd; do
  grep -q "^\"[^\"]*$f\" = " "$tmp/out.txt" || fail "db fs/dnam does not show $f"
done
names=$(grep -c '^"[^"]*" = "' "$tmp/out.txt")
# (an entry a file)
files=$("$b/stdb" dump "$tmp/d1.img" | wc -l | tr -d ' ')
[ "$names" -eq $((files + 1)) ] || fail "db fs/dnam shows $names names: not the first session's $files and one more"
grep -q '^db: not a tree page: 3' "$tmp/err.txt" "$tmp/out.txt" || fail "db -p took a page that is not a tree's"
echo "test-store: read back after a second boot; db walks the trees"


# ---- 3. power cuts -----------------------------------------------------------------------
cat >"$tmp/s3.txt" <<'EOF'
seq 3000 > /cut/c1
echo one > /cut/c2
seq 20000 > c3
cp /doc/motd c4
tag c4 cut
echo two > /cut/c2
halt
EOF
run "$tmp/s3.txt" "$disk" -w "$tmp/ref.img" || fail "the cut session did not end well"
"$b/stdb" dump "$tmp/ref.img" >"$tmp/ref.txt"
cat >"$tmp/s4.txt" <<'EOF'
ls /cut
halt
EOF
cuts=0
ncut=1
step=${CUT_STEP:-13}
while :; do
  cache=""
  [ $((ncut % 2)) -eq 0 ] && cache="--disk-cache $ncut"
  # shellcheck disable=SC2086
  run "$tmp/s3.txt" "$disk" -w "$tmp/c.img" --disk-cut "$ncut" $cache
  grep -q 'power cut' "$tmp/err.txt" || break # the session ended before the cut
  "$b/stdb" check "$tmp/c.img" >/dev/null 2>"$tmp/check.txt" ||
    { cat "$tmp/check.txt" >&2; fail "cut after $ncut blocks ($cache): the disk fails its check"; }
  "$b/stdb" dump "$tmp/c.img" >"$tmp/c.txt"
  python3 - "$tmp" "$ncut" <<'EOF' || exit 1
import sys
tmp, n = sys.argv[1], sys.argv[2]
def dump(p):
    d = {}
    for l in open(p):
        w = l.split()
        d[w[0]] = " ".join(w[1:])
    return d
d0, ref, c = dump(tmp + "/dump0.txt"), dump(tmp + "/ref.txt"), dump(tmp + "/c.txt")
for k, v in d0.items():
    assert c.get(k) == v, "cut after %s blocks: a file of the original disk changed: %s" % (n, k)
one = "size=4 sum=" # c2 holds "one\n" before it holds "two\n"
for k, v in c.items():
    if k in d0: continue
    assert k in ref, "cut after %s blocks: a file from nowhere: %s" % (n, k)
    size = v.split()[0]
    whole = v.split()[:2] == ref[k].split()[:2]
    assert whole or size == "size=0" or (k == "c2" and size == "size=4"), \
        "cut after %s blocks: %s is neither absent, empty nor whole: %s" % (n, k, v)
EOF
  if [ $((cuts % 8)) -eq 0 ]; then # and the machine boots from it
    run "$tmp/s4.txt" "$tmp/c.img" || fail "cut after $ncut blocks: the machine does not boot from the disk"
    grep -q 'all cores halted' "$tmp/out.txt" || fail "cut after $ncut blocks: the boot did not reach the shell"
  fi
  cuts=$((cuts + 1))
  ncut=$((ncut + step))
done
[ "$cuts" -ge 10 ] || fail "only $cuts cuts fell inside the session"
echo "test-store: $cuts power cuts (every $step blocks, every other one with a write cache losing blocks): each disk passes its check and holds whole files"
# ---- 4. snapshots ------------------------------------------------------------------------
cat >"$tmp/s5.txt" <<'EOF'
echo one > /notes/v
seq 30000 > keep
snap first
echo two > /notes/v
rm keep
seq 9000 > other
snap second
echo three > /notes/v
tag /notes/v late
cat /@first/notes/v
cat /@second/notes/v
cat /notes/late/v
wc < /@first/keep
ls /@first/notes
tags /@first/notes/v
echo x > /@first/w
rm /@first/notes/v
snap
df
halt
EOF
run "$tmp/s5.txt" "$disk" -w "$tmp/sn.img" || fail "the snapshot session did not end well"
python3 - "$tmp/out.txt" <<'EOF' || { cat "$tmp/out.txt" >&2; exit 1; }
import sys
t = open(sys.argv[1], errors="replace").read()
def after(cmd, n=1):
    i = t.index("$ " + cmd + "\n") + len(cmd) + 3
    return t[i:].split("\n")[:n]
assert after("cat /@first/notes/v") == ["one"], "the first snapshot's file"
assert after("cat /@second/notes/v") == ["two"], "the second snapshot's file"
assert after("cat /notes/late/v") == ["three"], "the live file (moved by a tag since)"
assert after("wc < /@first/keep")[0].split()[0] == "30000", "a file deleted since, read from its snapshot"
assert after("tags /@first/notes/v")[0].rstrip().endswith("notes"), "a snapshot shows the tags of its time"
assert "cannot open /@first/w" in t and "no such file: /@first/notes/v" in t, "a snapshot was written"
assert after("snap", 2)[0].startswith("first ") and after("snap", 2)[1].startswith("second "), "the list"
EOF
"$b/stdb" check "$tmp/sn.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "a disk with snapshots fails its check"; }
used1=$(grep '^disk:' "$tmp/out.txt" | tail -1 | awk '{print $4}')
cat >"$tmp/s6.txt" <<'EOF'
cat /@first/notes/v
wc < /@first/keep
snap -d first
cat /@first/notes/v
cat /@second/notes/v
snap -d second
snap
df
halt
EOF
run "$tmp/s6.txt" "$tmp/sn.img" -w "$tmp/sn2.img" || fail "the boot from a disk with snapshots did not end well"
grep -q '^one$' "$tmp/out.txt" && grep -q '^two$' "$tmp/out.txt" && grep -q '^30000 ' "$tmp/out.txt" && grep -q '(no snapshots)' "$tmp/out.txt" ||
  { cat "$tmp/out.txt" >&2; fail "snapshots after a second boot: read, deleted"; }
"$b/stdb" check "$tmp/sn2.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk after its snapshots were deleted fails its check"; }
used2=$(grep '^disk:' "$tmp/out.txt" | tail -1 | awk '{print $4}')
[ "$used2" -lt "$used1" ] || fail "deleting the snapshots freed nothing ($used1 blocks used before, $used2 after)"
echo "test-store: snapshots: read as they were, not writable, checked on the disk, kept across a boot; deleting them freed $((used1 - used2)) blocks"
# ---- 5. restoring a snapshot -------------------------------------------------------------
# A session stops right after taking a snapshot; another goes on changing
# files (and takes a second snapshot), then restores the first: its disk
# must hold exactly what the first session's does, pass the check with the
# snapshots on it and after they are deleted, and the second snapshot must
# still read.
printf 'echo one > /notes/a\nseq 2000 > nums\nsnap s1\nhalt\n' >"$tmp/r0.txt"
run "$tmp/r0.txt" "$disk" -w "$tmp/r0.img" || fail "the session before the restore did not end well"
cat >"$tmp/r1.txt" <<'EOF'
echo one > /notes/a
seq 2000 > nums
snap s1
echo two > /notes/a
seq 50000 > big
rm /doc/motd
rm nums
tag /notes/a later
mv /doc/about about2
snap s2
echo three > /notes/a
snap -r s1
cat /notes/a
cat /@s2/notes/later/a
ls big
snap -r nosuch
halt
EOF
run "$tmp/r1.txt" "$disk" -w "$tmp/r1.img" || fail "the restore session did not end well"
grep -q '^one$' "$tmp/out.txt" && grep -q '^two$' "$tmp/out.txt" && grep -q 'no such tag or file: big' "$tmp/out.txt" &&
  grep -q 'cannot restore' "$tmp/out.txt" || { cat "$tmp/out.txt" >&2; fail "after the restore: the old file, the later snapshot, the file made since"; }
"$b/stdb" check "$tmp/r1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk after a restore fails its check"; }
"$b/stdb" dump "$tmp/r0.img" >"$tmp/r0.dump"
"$b/stdb" dump "$tmp/r1.img" >"$tmp/r1.dump"
[ "$("$b/stdb" snaps "$tmp/r1.img" | cut -d' ' -f1 | tr '\n' ' ')" = "s1 s2 " ] || fail "stdb snaps does not list the two snapshots"
"$b/stdb" -s s1 dump "$tmp/r1.img" | cmp -s - "$tmp/r0.dump" || fail "the snapshot read on the host (stdb -s) is not the disk of that time"
[ "$("$b/stdb" -s s2 get "$tmp/r1.img" a)" = two ] || fail "a file read through the later snapshot on the host"
cmp -s "$tmp/r0.dump" "$tmp/r1.dump" || { diff "$tmp/r0.dump" "$tmp/r1.dump" | head -5 >&2; fail "the restored disk is not the disk of the snapshot"; }
printf 'snap -d s2\nsnap -d s1\ncat /notes/a\ndf\nhalt\n' >"$tmp/r2.txt"
run "$tmp/r2.txt" "$tmp/r1.img" -w "$tmp/r2.img" || fail "the boot after a restore did not end well"
"$b/stdb" check "$tmp/r2.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk after the restore's snapshots were deleted fails its check"; }
"$b/stdb" dump "$tmp/r2.img" | cmp -s - "$tmp/r0.dump" || fail "deleting the snapshots after a restore changed the files"
echo "test-store: a snapshot restored: the disk holds what it held then; the later snapshot still reads; nothing is lost when both are deleted"
# ---- 6. the store for programs -----------------------------------------------------------
cat >"$tmp/k1.txt" <<'EOF'
db put app/conf colour amber
db put app/conf size 42
db put app/log 0001 started
db put app/conf size 43
db del app/log 0001
db put app/log 0002 again
db get app/conf size
db put fs/dnam evil x
db get fs/dnam motd
forth db.fs put app/forth k1 from-forth
forth db.fs put app/forth k2 gone
forth db.fs del app/forth k2
forth db.fs get app/conf colour
db get app/forth k1
echo --fscan; forth db.fs scan app/conf
forth db.fs get fs/dnam motd
halt
EOF
run "$tmp/k1.txt" "$disk" -w "$tmp/k1.img" || fail "the session with a namespace of its own did not end well"
grep -q '^43$' "$tmp/out.txt" || { cat "$tmp/out.txt" >&2; fail "db get does not answer what db put wrote"; }
[ "$(grep -c '^db: refused' "$tmp/out.txt")" -eq 3 ] || fail "the file system's namespace was not refused to db put and db get (and to db.fs)"
grep -q '^amber$' "$tmp/out.txt" && grep -q '^from-forth$' "$tmp/out.txt" || { cat "$tmp/out.txt" >&2; fail "the Forth words for the store (db.fs) do not get what was put"; }
sed -n '/^--fscan$/,$p' "$tmp/out.txt" | grep '^"' | head -2 >"$tmp/fscan.txt"
printf '"colour" = "amber"\n"size" = "43"\n' | cmp -s - "$tmp/fscan.txt" || { cat "$tmp/fscan.txt" >&2; fail "forth db.fs scan does not list the tree"; }
"$b/stdb" check "$tmp/k1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk with a program's namespace fails its check"; }
"$b/stdb" dump "$tmp/k1.img" | grep '^app/' >"$tmp/k1.dump"
printf 'app/conf "colour" = "amber"\napp/conf "size" = "43"\napp/forth "k1" = "from-forth"\napp/log "0002" = "again"\n' | cmp -s - "$tmp/k1.dump" ||
  { cat "$tmp/k1.dump" >&2; fail "the namespace on the disk is not what was put"; }
"$b/stdb" dump "$tmp/k1.img" | grep -v '^app/' | cmp -s - "$tmp/dump0.txt" || fail "a program's namespace changed the file system"
{ printf 'db get app/log 0002\ndb app/conf\n'
  i=0; while [ $i -lt 300 ]; do printf 'db put app/many k%04d v%d\n' $i $((i * 7)); i=$((i + 1)); done
  printf 'echo --scan; db scan app/many\nhalt\n'; } >"$tmp/k2.txt"
run "$tmp/k2.txt" "$tmp/k1.img" || fail "the boot from a disk with a program's namespace did not end well"
grep -q '^again$' "$tmp/out.txt" && grep -q '^"size" = "43"$' "$tmp/out.txt" || fail "a program's namespace after a second boot"
# db scan asks the server (DBSCAN), part by part: 300 records in key order
sed -n '/^--scan$/,$p' "$tmp/out.txt" | grep '^"k' >"$tmp/scan.txt"
i=0; while [ $i -lt 300 ]; do printf '"k%04d" = "v%d"\n' $i $((i * 7)); i=$((i + 1)); done | cmp -s - "$tmp/scan.txt" ||
  { head -3 "$tmp/scan.txt" >&2; fail "db scan does not list the 300 records put, in order"; }
echo "test-store: a namespace of a program's own: put, get, del, on the disk as put, read after a boot, 300 records scanned in parts; the same from Forth (db.fs); fs refused"
# ---- 7. attributes and terms -------------------------------------------------------------
cat >"$tmp/a1.txt" <<'EOF'
echo x > /t/a1
echo yy > /t/a2
echo zzz > /t/a3
attr /t/a1 colour red
attr /t/a1 year 1984
attr /t/a2 colour blue
attr /t/a2 year 2001
attr /t/a3 year 1999
attr /t/a1 colour green
attr -d /t/a1 year
attr /t/a1
attr /t/a1 size 5
echo --blue; ls /t/colour=blue
echo --eq1; ls /colour=blue
echo --eq2; ls /year=1999
echo --eq3; ls /colour=mauve
echo --eq4; ls /size=4/year=1999
echo --old; ls '/t/year<2000'
echo --new; ls '/t/year>1999'
echo --big; ls '/t/size>2'
echo --pre; ls /bin/ca*
echo --open; cat /t/colour=blue/a2; cat /t/colour=blue/a1
rm /t/a2
echo --gone; ls /t/colour=blue
halt
EOF
run "$tmp/a1.txt" "$disk" -w "$tmp/a1.img" || fail "the attribute session did not end well"
python3 - "$tmp/out.txt" <<'EOF' || { cat "$tmp/out.txt" >&2; exit 1; }
import sys
t = open(sys.argv[1], errors="replace").read()
def sect(mark):
    i = t.rindex("\n--" + mark + "\n") + len(mark) + 4
    out = []
    for l in t[i:].split("\n"):
        if l.startswith("--") or "strata$" in l: break
        out.append(l.split()[0] if l.split() else "")
    return [x for x in out if x]
assert "colour = green" in t and "year = 1984" not in t.split("strata$ attr /t/a1\n")[-1].split("strata$")[0], "attr lists what was set last"
assert "attr: cannot set size" in t, "size is not an attribute to set"
assert sect("blue") == ["a2"], sect("blue")
assert sect("eq1") == ["a2", "t/"] and sect("eq2") == ["a3", "t/"], "a term alone (the index walked): %r %r" % (sect("eq1"), sect("eq2"))
assert sect("eq3") == ["(no"] and sect("eq4") == ["a3", "t/"], "a term alone: no such value; two terms: %r %r" % (sect("eq3"), sect("eq4"))
assert sect("old") == ["a3"], sect("old")
assert sect("new") == ["a2"], sect("new")
assert sect("big") == ["a2", "a3"], sect("big")
assert sect("pre") == ["cat"], sect("pre")
assert sect("open")[:1] == ["yy"] and "no such file: /t/colour=blue/a1" in t, "a term in a path that opens"
assert sect("gone") == ["(no"], sect("gone")
EOF
"$b/stdb" check "$tmp/a1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk with attributes fails its check (records and index)"; }
"$b/stdb" dump "$tmp/a1.img" | grep '^a[13] ' >"$tmp/a1.dump"
grep -q '^a1 .* colour="green"$' "$tmp/a1.dump" && grep -q '^a3 .* year=1999$' "$tmp/a1.dump" ||
  { cat "$tmp/a1.dump" >&2; fail "the attributes on the disk are not the ones set"; }
echo "test-store: attributes set, changed, taken away; terms in paths (=, <, >, size, PREFIX*) narrow listings and opens; the index checked"
# ---- 8. boot objects written inside the OS -----------------------------------------------
# The fs and dev servers' own files are written again (through copies, with
# other files between so their pages do not come out in one run by
# themselves): the disk passes its check (the manifest names every boot
# object, each in one run of pages), holds the same bytes, and boots.
cat >"$tmp/b1.txt" <<'EOF'
seq 3000 > /t/gap1
cp /sys/fs /t/fscopy
seq 3000 > /t/gap2
cp /t/fscopy /sys/fs
cp /sys/dev /t/devcopy
rm /t/gap1
cp /t/devcopy /sys/dev
mv /sys/fs /sys/fs2
rm /sys/proc
snap b1
cp /t/fscopy /sys/fs
snap -r b1
snap -d b1
halt
EOF
run "$tmp/b1.txt" "$disk" -w "$tmp/b1.img" || fail "the session that writes boot objects did not end well"
"$b/stdb" check "$tmp/b1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk with boot objects written again fails its check"; }
"$b/stdb" dump "$disk" | grep -E '^(fs|dev|proc) ' >"$tmp/b0.dump"
"$b/stdb" dump "$tmp/b1.img" | grep -E '^(fs|dev|proc) ' | cmp -s - "$tmp/b0.dump" || fail "the boot objects are not what they were (written again; rename and rm refused)"
[ "$("$b/stdb" info "$disk" | grep '^boot manifest')" != "$("$b/stdb" info "$tmp/b1.img" | grep '^boot manifest')" ] || fail "the boot manifest was not written anew"
printf 'cat /t/gap2 | wc\necho booted-again\nhalt\n' >"$tmp/b2.txt"
run "$tmp/b2.txt" "$tmp/b1.img" || fail "the boot from servers written inside the OS did not end well"
grep -q '^booted-again$' "$tmp/out.txt" || { cat "$tmp/out.txt" >&2; fail "the OS does not boot from servers written inside it"; }
echo "test-store: boot objects written inside the OS: one run of pages each, the manifest anew, the OS boots from them"
# ---- 9. fsck inside the OS ----------------------------------------------------------------
# fsck agrees with `stdb check` on a disk with files written, a snapshot and
# a program's tree (the same count of free pages); then a byte of a tree
# page nobody reads at boot (the root of app/x) is changed on the disk, and
# fsck says which page and ends with 1 while the files still read.
cat >"$tmp/f1.txt" <<'EOF'
echo one > /t/a
seq 30000 > /t/b
snap s1
rm /t/b
db put app/x k v
fsck
echo fsck-code $?
db
halt
EOF
run "$tmp/f1.txt" "$disk" -w "$tmp/f1.img" || fail "the session before fsck did not end well"
grep -q '^fsck-code 0$' "$tmp/out.txt" && grep -q '^fsck: commit .*: no problems$' "$tmp/out.txt" ||
  { cat "$tmp/out.txt" >&2; fail "fsck finds problems on a good disk"; }
"$b/stdb" check "$tmp/f1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk fsck passed fails its check on the host"; }
f1=$(sed -n 's/^fsck: commit .* \([0-9]*\) free, .*/\1/p' "$tmp/out.txt")
f2=$(sed -n 's/.* \([0-9]*\) free, .*/\1/p' "$tmp/check.txt")
[ -n "$f1" ] && [ "$f1" = "$f2" ] || fail "fsck counts $f1 free pages, stdb check $f2"
pg=$(sed -n 's/^app\/x  *root page \([0-9]*\),.*/\1/p' "$tmp/out.txt")
[ -n "$pg" ] || fail "db does not show the tree app/x"
python3 - "$tmp/f1.img" "$pg" <<'EOF'
import sys
f = open(sys.argv[1], "r+b")
f.seek(int(sys.argv[2]) * 4096 + 100)
b = f.read(1)
f.seek(-1, 1)
f.write(bytes([b[0] ^ 0x40]))
EOF
printf 'fsck\necho fsck-code $?\ncat /t/a\nhalt\n' >"$tmp/f2.txt"
run "$tmp/f2.txt" "$tmp/f1.img" || fail "the boot from the damaged disk did not end well"
grep -q "^fsck: bad checksum in page $pg\$" "$tmp/out.txt" && grep -q '^fsck-code 1$' "$tmp/out.txt" && grep -q '^one$' "$tmp/out.txt" ||
  { cat "$tmp/out.txt" >&2; fail "fsck does not report the damaged page"; }
echo "test-store: fsck inside the OS: a good disk passes with the host's count of free pages; a damaged tree page is named"
# ---- 10. a full disk loses one writer's work, not another's ---------------------------------
# A shell writes a line into a file and sleeps with the file open; meanwhile
# seq writes more than the disk holds. seq's file is given up (empty, its
# space back); the first file gets its second line and is whole.
cat >"$tmp/d1.txt" <<'EOF'
echo echo one > /t/s1
echo sleep 20 >> /t/s1
echo echo two >> /t/s1
sh < /t/s1 > /t/a &
sleep 0.3
seq 2000000 > /t/huge
echo --after; df; ls /t
wait
echo --a; cat /t/a
echo --end; df
fsck
halt
EOF
run "$tmp/d1.txt" "$disk" -w "$tmp/d1.img" -m 40000000000 || fail "the session that fills the disk did not end well"
python3 - "$tmp/out.txt" <<'EOF' || { cat "$tmp/out.txt" >&2; exit 1; }
import sys, re
t = open(sys.argv[1], errors="replace").read()
after, a, end = t.split("\n--after\n")[1], t.split("\n--a\n")[1], t.split("\n--end\n")[1]
assert re.search(r"^huge +0$", after, re.M), "the file that did not fit is not empty"
assert a.startswith("one\ntwo\n"), "the other writer's file is not whole"
# (the floor: what the ordinary disk leaves free, less some room for its growth)
free = [int(x) for x in re.findall(r"(\d+) free", after.split("strata$")[0] + end.split("strata$")[0])]
assert len(free) == 2 and free[1] > 7000 and abs(free[0] - free[1]) < 64, "the space of the file given up did not come back: %r" % free
assert "no problems" in end, "fsck after a full disk"
EOF
"$b/stdb" check "$tmp/d1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk after it was full fails its check"; }
[ "$("$b/stdb" get "$tmp/d1.img" a)" = "$(printf 'one\ntwo')" ] || fail "the other writer's file on the disk"
echo "test-store: a full disk: the file that did not fit is given up and its space is back; a file another program was writing is whole"
# ---- 11. names per directory -----------------------------------------------------------------
# A file's directory is the set of its tags. One name in a directory, in its
# subdirectory and in the root: three files, each read by its path; a
# directory that has the name refuses a second file of it; a move frees it.
cat >"$tmp/n1.txt" <<'EOF'
echo in-a > /na/same
echo in-sub > /na/sub/same
echo in-root > same
tag /na/same sub
echo deep > /na/sub/deep
mv /na/sub/same /nc/moved
tag /na/same sub
echo --ls-na; ls /na
echo --ls-sub; ls /na/sub
echo --cat; cat /na/sub/same same /nc/moved /na/sub/deep /sub/na/deep
cd /na/sub
echo --cwd; cat deep
halt
EOF
run "$tmp/n1.txt" "$disk" -w "$tmp/n1.img" || fail "the session with one name in several directories did not end well"
python3 - "$tmp/out.txt" <<'EOF' || { cat "$tmp/out.txt" >&2; exit 1; }
import sys
t = open(sys.argv[1], errors="replace").read()
def sect(mark):
    out = []
    for l in t.split("\n--" + mark + "\n")[1].split("\n"):
        if l.startswith("--") or "strata" in l: break
        out.append(l.split()[0] if l.split() else "")
    return [x for x in out if x]
assert t.count("cannot tag /na/same with sub") == 1, "a directory that has the name took a second file of it (or refused it when it was free)"
assert sect("ls-na") == ["sub/"], "a directory with only a subdirectory: %r" % sect("ls-na")
assert sect("ls-sub") == ["same", "deep"], "a subdirectory's files: %r" % sect("ls-sub")
assert sect("cat") == ["in-a", "in-root", "in-sub", "deep", "deep"], "each file by its path: %r" % sect("cat")
assert sect("cwd") == ["deep"], "a name alone in a subdirectory"
EOF
"$b/stdb" check "$tmp/n1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk with one name in several directories fails its check"; }
"$b/stdb" dump "$tmp/n1.img" | grep -E '^(same|moved|deep) ' | sed 's/ sum=[0-9a-f]*//' >"$tmp/n1.dump"
printf 'deep size=5 tags=na,sub\nmoved size=7 tags=nc\nsame size=5 tags=na,sub\nsame size=8\n' | cmp -s - "$tmp/n1.dump" ||
  { cat "$tmp/n1.dump" >&2; fail "the files on the disk are not the two of one name, the moved one and the one in a subdirectory"; }
[ "$("$b/stdb" get "$tmp/n1.img" /na/sub/same)" = in-a ] && [ "$("$b/stdb" get "$tmp/n1.img" /same)" = in-root ] || fail "stdb get by path"
echo "test-store: names per directory: one name in a directory, its subdirectory and the root; a refused tag, a move; the disk checked"
# ---- 12. two programs writing at once -------------------------------------------------------
# Each byte is a request, and the two take turns: every turn commits the
# other's bytes first. Each file must hold its own bytes and nothing else.
cat >"$tmp/w1.txt" <<'EOF'
sched 1ms
-c 6 spin 12 a > /t/sa &
-c 6 spin 12 b > /t/sb &
wait
echo --both; cat /t/sa /t/sb
halt
EOF
run "$tmp/w1.txt" "$disk" -w "$tmp/w1.img" || fail "the session with two writers did not end well"
[ "$("$b/stdb" get "$tmp/w1.img" /t/sa)" = aaaaaaaaaaaa ] && [ "$("$b/stdb" get "$tmp/w1.img" /t/sb)" = bbbbbbbbbbbb ] ||
  { "$b/stdb" get "$tmp/w1.img" /t/sa | od -c | head -3 >&2; fail "two programs writing at once: a file does not hold its own bytes"; }
"$b/stdb" check "$tmp/w1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk two programs wrote at once fails its check"; }
echo "test-store: two programs writing a byte at a time, in turns: each file holds its own bytes"
# ---- 13. the store for programs on a full disk ---------------------------------------------
# Files fill the disk, from large to small, each until one does not fit;
# then puts into a program's tree until one is refused. A batch is
# forwarded by fs and committed alone by db: when the disk has no room for
# it, only the batch is given up, and fs is not told of an abort: it goes
# on reading (its trees still open) and the values put before are there.
# Growth stops ST_RESD pages (64) short of what a delete may use, so the
# full disk is not stuck: a file is removed, and a new one written.
v=$(printf 'v%.0s' $(seq 200))
{
  for i in $(seq 1 16); do echo "seq 100000 > /t/l$i"; done
  for i in $(seq 1 12); do echo "seq 10000 > /t/m$i"; done
  for i in $(seq 1 12); do echo "seq 1000 > /t/s$i"; done
  for i in $(seq 1 40); do echo "seq 100 > /t/t$i"; done
  echo "echo --puts"
  for i in $(seq 100 499); do echo "db put full/t k$i $v"; done
  echo "echo --after"
  echo "cat /t/l1 | wc"
  echo "db get full/t k100 | wc"
  echo "ls /t | wc"
  echo "rm /t/l1"
  echo "echo written > /t/after; cat /t/after"
  echo "db del full/t k100"
  echo "echo --end"
  echo "fsck"
  echo "halt"
} >"$tmp/p1.txt"
run "$tmp/p1.txt" "$disk" -w "$tmp/p1.img" -m 40000000000 || fail "the session that fills the disk with a program's tree did not end well"
python3 - "$tmp/out.txt" <<'PYEOF' || { tail -40 "$tmp/out.txt" >&2; exit 1; }
import sys
t = open(sys.argv[1], errors="replace").read()
puts, after = t.split("\n--puts\n")[1].split("\n--after\n")
after, end = after.split("\n--end\n")
assert "db: refused" in puts, "no put was refused: the disk did not fill"
assert puts.split("db: refused")[0].count("db put") >= 1, "the first put was refused"
assert "\n1 1 201\n" in after, "a value put before the disk filled is gone"
assert "100000 100000 588895" in after, "fs does not read a file after the program's batch was given up"
assert "no such file" not in after, "a file could not be removed from the full disk"
assert "\nwritten\n" in after, "no file was written after one was removed from the full disk"
assert "refused" not in after, "a delete from the program's tree was refused on the full disk"
assert "no problems" in end, "fsck after a program's batch did not fit"
PYEOF
"$b/stdb" check "$tmp/p1.img" >"$tmp/check.txt" 2>&1 || { cat "$tmp/check.txt" >&2; fail "the disk after a program's batch did not fit fails its check"; }
echo "test-store: a program's batch the full disk has no room for is given up alone; fs goes on, and the full disk is emptied: a file removed, another written"
echo "test-store: OK"
