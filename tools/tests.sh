# The tests of `make test`, one per line, read by tools/run-tests.sh (see
# doc/testing.md).
#
#   t NAME TIER NEEDS INPUTS COMMAND
#
# TIER    fast (make test-fast), mid (make test-mid adds these) or full
#         (make test adds these)
# NEEDS   the make targets that build what it reads (build-main: the tools,
#         the simulators, the examples, StrataOS; see the Makefile)
# INPUTS  what it reads, for the result cache and for the selection by what
#         changed: emu rtl dbg sasm stdb stdb-test (the programs in its build
#         directory), os (boot ROM and disk), ex (every example; ex:NAME:
#         one), forth (the bare-metal image), wasm, wasmrtl, and files or
#         directories (the files on its command line and those its script
#         names are added)
# COMMAND runs from the repository's root with BUILD and NCORES set; $B is
#         the build directory. Its exit status is the verdict; it keeps its
#         scratch files to itself (mktemp), since tests run at the same time.
#
# D is the build directory of the tests that follow ('$B': the default
# configuration; '$B/small' and the like: another RTL configuration).

OS='$B/bootrom.stx $B/disk.img'

# ---- the examples, emulator against RTL instruction by instruction ------------
for e in examples/*.s; do
  e=$(basename "$e" .s)
  case $e in gfx) tier=mid ;; *) tier=fast ;; esac    # (gfx: 10 million RTL cycles)
  t "ex-$e" $tier build-main "emu rtl ex:$e" "tools/compare.sh \$B/examples/$e.stx"
done

# ---- the store on the host -------------------------------------------------------
t stdb-model   mid  build-stdb-test stdb-test '$B/stdb-test'
t stdb-million mid  build-stdb-test stdb-test '$B/stdb-many 1000000'
t stdb-small   fast build-stdb-test stdb-test '$B/stdb-many 20000 1024'

# ---- StrataOS sessions in lockstep with the RTL --------------------------------
# (a short session first: the boot, a file, a two-core program, a pipeline, halt)
t boot-short   mid  build-main "emu rtl os stdb" "tools/compare-boot.sh $OS os/demo-short.txt short"
t boot         full build-main "emu rtl os stdb" "tools/compare-boot.sh $OS os/demo.txt"
t boot-guests  full build-main "emu rtl os stdb" "tools/compare-boot.sh $OS os/guest-demo.txt guests"

# ---- StrataOS ---------------------------------------------------------------------
t break        full build-main "emu rtl os" "tools/test-break.sh $OS"
t sh           fast build-main "emu os" "tools/test-sh.sh $OS"
t vi           fast build-main "emu os" "tools/test-vi.sh $OS"
t nav          fast build-main "emu os" "tools/test-nav.sh $OS"
t nav-ws       mid  build-main "emu os" "tools/test-nav.sh -w $OS"
t vic          fast build-main "emu os" "tools/test-vic.sh $OS"
t vifs         mid  build-main "emu os" "tools/test-vifs.sh $OS"
t vicfs        mid  build-main "emu os" "tools/test-vic.sh -f $OS"
t viv          fast build-main "emu os" "tools/test-viv.sh $OS"
t vivfs        mid  build-main "emu os" "tools/test-viv.sh -f $OS"
t fs-progs     mid  build-main "emu os" "tools/test-fs-progs.sh $OS"
t store        mid  build-main "emu os stdb" "tools/test-store.sh $OS"
t files        fast "build-main build-test-disks" "emu stdb" 'tools/test-files.sh $B/bootrom.stx $B/files-test/disk.img'
t net          mid  build-main "emu os" "tools/test-net.sh $OS"
t lan-switch   fast build-main "\$B/strata-switch tools/strata-switch.c common/wskey.h common/netnat.h tools/test-lan-switch.out" 'python3 tools/test-lan-switch.py $B/strata-switch'
# (the JavaScript switch, site/play/switch.js, on the same script: the same answers)
if command -v node >/dev/null 2>&1; then
  t lan-switch-js fast build-main "site/play/switch.js tools/switch-node.mjs tools/test-lan-switch.py tools/test-lan-switch.out" 'python3 tools/test-lan-switch.py "node tools/switch-node.mjs"'
else
  skip lan-switch-js "needs node"
fi
t lan          mid  build-main "emu os \$B/strata-switch common/net.h" "tools/test-lan.sh $OS"
t swarm        mid  build-main "emu os \$B/strata-switch \$B/disk-lan.img" "tools/test-swarm.sh $OS"
t swarm-intr   mid  build-main "emu os \$B/strata-switch \$B/disk-lan.img" "python3 -I tools/test-swarm-intr.py $OS"
t lan-nat      mid  build-main "emu os \$B/strata-switch common/net.h common/netnat.h tools/net-echo.py" "tools/test-lan.sh -n $OS"
t wlan         mid  build-main "emu os \$B/strata-wlan \$B/strata-switch common/wlan.h common/display.h" "tools/test-wlan.sh $OS"
t lan-rtl      full build-main "emu rtl os \$B/strata-switch common/net.h" "tools/test-lan.sh -r $OS"
t http         mid  "build-main build-test-disks" "emu" 'tools/test-http.sh $B/bootrom.stx $B/http-test/disk.img'
t ws           mid  build-main "emu os" "tools/test-ws.sh $OS"
t wdoom        mid  build-main "emu os" "tools/test-wdoom.sh $OS"
t kira         full build-main "emu os" "tools/test-kira.sh $OS"
t plat         full build-main "emu os" "tools/test-plat.sh $OS"
t sushi        full build-main "emu os" "tools/test-sushi.sh $OS"
t preempt      fast build-main "emu os" "tools/test-preempt.sh $OS"
t forth-os     fast "build-main build-test-disks" "emu os \$B/forth-test/disk.img lang/forth/tests" 'lang/forth/tests/run-os.sh'
t isolate      mid  "build-main build-test-disks" "emu" 'tools/test-isolate.sh $B/bootrom.stx $B/isol-test/disk.img'
t far          fast "build-main build-test-disks" "emu" 'tools/test-far.sh $B/bootrom.stx $B/far-test/disk.img'
t paged        mid  "build-main build-test-disks" "emu" 'tools/test-paged.sh $B/bootrom.stx $B/paged-test/disk.img'
t guest        mid  build-main "emu os" "tools/test-guest.sh $OS"
t guest-os     mid  build-main "emu os" "tools/test-guest-os.sh $OS"
t procs        full build-main "emu os" "tools/test-procs.sh $OS"
t boot-jit     mid  build-main "emu os" "tools/test-boot-jit.sh $OS os/demo.txt"
t wdb          mid  build-main "emu os" "tools/test-wdb.sh $OS"
t dbg-msgs     fast build-main "emu dbg os \$B/kernel.map \$B/msgops.txt" "tools/test-dbg-msgs.sh $OS"
t fsunits      fast build-main '$B/prog/fs' 'python3 tools/check-fsunits.py $B/prog/fs'
# the StrataOS pages (site/os/) against the servers' dispatch code and comments
t web-os       fast build-main "os/kernel.s os/kunits os/servers os/ws os/lib site/os doc/manual" 'python3 tools/web-os.py --check'

# ---- the C compiler inside StrataOS: a few tests of every rung and the example
#      programs; the bootstrap (cc0 compiles cc.c, which reproduces itself)
t cc-ladder    mid  build-main "emu os lang/cc/tests/ladder.py lang/cc/tests/ladder" 'CC_OUT=$B/test-cc-ladder lang/cc/tests/run.sh -f lang/cc/tests/ladder/FAST.txt'
t cc-ladder-rn mid  build-main "emu os lang/cc/tests/ladder.py lang/cc/tests/ladder" 'CC_OUT=$B/test-cc-ladder-rn CC_FLAGS="-r -n" lang/cc/tests/run.sh -f lang/cc/tests/ladder/FAST.txt'
t cc           mid  build-main "emu os" "tools/test-cc.sh $OS"
t cc-own       mid  build-main "emu os lang/cc/tests/ladder.py lang/cc/tests/own" 'CC_OUT=$B/test-cc-own lang/cc/tests/run.sh lang/cc/tests/own/*.c'
t cc-boot      mid  build-main "emu os" "tools/test-cc-boot.sh $OS"

# ---- Stratalk (lang/stratalk): the test vectors under StrataOS; the compiler in
#      the image against the host's, every method; the server classes as os/spec
#      gives them; the vectors on the host's reference interpreter
t stratalk       mid  build-main "emu os lang/stratalk" 'lang/stratalk/tests/run.sh'
t stratalk-jit   mid  build-main "emu os lang/stratalk" 'lang/stratalk/tests/run.sh -j'
t stratalk-window mid build-main "emu os lang/stratalk" 'lang/stratalk/tests/window.sh'
t stratalk-browser mid build-main "emu os lang/stratalk" 'lang/stratalk/tests/browser.sh'
t stratalk-examples mid build-main "emu os lang/stratalk" 'lang/stratalk/tests/examples.sh && lang/stratalk/tests/examples.sh -h'
t stratalk-check mid  build-main "lang/stratalk os/spec" 'python3 lang/stratalk/host/stratalk.py check $B/stratalk/stratalk.image lang/stratalk/kernel/LOAD && python3 lang/stratalk/host/osgen.py --check lang/stratalk/kernel/OSServers.st'
t stratalk-host  mid  build-main "lang/stratalk" 'lang/stratalk/tests/run.sh -h'
# the site's Stratalk page: every class and method described; the comments'
#      examples (EXPR >>> RESULT) as the REPL prints them under StrataOS
t web-stratalk  fast build-main "lang/stratalk doc/manual/gen/genstratalk.py" 'python3 doc/manual/gen/genstratalk.py --check'
t stratalk-doc  mid  build-main "emu os lang/stratalk doc/manual/gen/genstratalk.py" 'lang/stratalk/tests/doc.sh'
# ---- Stralog, the Prolog (lang/stralog): scripted sessions under StrataOS
t stralog      fast build-main "emu os lang/stralog/tests" "lang/stralog/tests/run.sh session $OS"
t stralog-bi   fast build-main "emu os lang/stralog/tests" "lang/stralog/tests/run.sh builtins $OS"
t stralog-files fast build-main "emu os lang/stralog/tests" "lang/stralog/tests/run.sh files $OS"
t stralog-demos fast build-main "emu os lang/stralog/tests lang/stralog/examples" "lang/stralog/tests/run.sh demos $OS"
t stralog-iso  fast build-main "emu os lang/stralog/tests" "lang/stralog/tests/run.sh iso $OS"
t stralog-ref  fast build-main "emu os lang/stralog/tests lang/stralog/examples doc/manual/web/stralog-ref.txt doc/manual/gen/genstralog.py" "lang/stralog/tests/ref.sh $OS"
t web-stralog   fast build-main "lang/stralog doc/manual/gen/genstralog.py doc/manual/web/stralog-ref.txt" 'python3 doc/manual/gen/genstralog.py --check'

# ---- the framebuffer, the JIT, the debuggers --------------------------------------
t fb           mid  build-main "emu rtl" 'tools/test-fb.sh $B/examples/gfx.stx'
t jit          fast "build-main build-forth" "emu ex forth" 'tools/test-jit.sh'
# (the debugger's engine in the WebAssembly build too, where that can be built)
if command -v node >/dev/null 2>&1 && command -v "${EMCC:-emcc}" >/dev/null 2>&1; then
  t dbg        mid  "build-main build-wasm" "emu dbg ex os wasm \$B/kernel.map" 'tools/test-dbg.sh'
else
  t dbg        mid  build-main "emu dbg ex os \$B/kernel.map" 'tools/test-dbg.sh'
fi

# ---- the conformance suite: each test on interpreter, JIT and RTL -----------------
for c in conformance/tests/*.s; do
  c=$(basename "$c" .s)
  t "conf-$c" fast build-main "emu rtl sasm conformance/tests/$c.s conformance/tests/lib conformance/tests/data conformance/xfail.txt" "conformance/run.sh $c"
done

# ---- the small (FPGA) configuration: 8 overlay map entries ------------------------
D='$B/small'
t small-examples full build-small "emu rtl ex" 'EMU_ARGS="-X 8" tools/compare.sh $B/small/examples/*.stx'
t small-boot     full build-small "emu rtl os stdb" 'EMU_ARGS="-X 8" tools/compare-boot.sh $B/small/bootrom.stx $B/small/disk.img os/demo.txt'

# ---- the fetch without the stream (STREAM=0) ----------------------------------------
D='$B/nostream'
t nostream-examples full build-nostream "emu rtl ex" 'tools/compare.sh $B/nostream/examples/*.stx'
t nostream-conf     full build-nostream "emu rtl sasm conformance/tests conformance/xfail.txt" 'conformance/run.sh'

# ---- both Local Stores in one single-port memory (LS_1P=1) ---------------------------
D='$B/ls1p'
t ls1p-examples full build-ls1p "emu rtl ex" 'tools/compare.sh $B/ls1p/examples/*.stx'
t ls1p-conf     full build-ls1p "emu rtl sasm conformance/tests conformance/xfail.txt" 'conformance/run.sh'
t ls1p-boot     full build-ls1p "emu rtl os stdb" 'tools/compare-boot.sh $B/ls1p/bootrom.stx $B/ls1p/disk.img os/demo.txt'

# ---- smaller Local Stores -----------------------------------------------------------
# (32/32: every example; 16/4 and 4/32: those whose data and stack, and code, fit)
lsb=""; for e in clock faults hello mandel pipeline race; do lsb="$lsb \$B/ls16-4/examples/$e.stx"; done
lsc=""; for e in clock faults hello mandel overlay race; do lsc="$lsc \$B/ls4-32/examples/$e.stx"; done
D='$B/ls32'
t ls32-examples  full build-ls32 "emu rtl ex" 'EMU_ARGS="-L 32" tools/compare.sh $B/ls32/examples/*.stx'
t ls32-lssize    full build-ls32 "emu rtl sasm conformance/tests/lssize.s conformance/tests/lib" 'EMU_ARGS="-L 32" conformance/run.sh lssize'
t ls32-boot      full "build-ls32 build-main" "emu rtl $OS" "EMU_ARGS=\"-L 32\" tools/test-ls-boot.sh $OS"
D='$B/ls16-4'
t ls16-4-examples full build-ls16-4 "emu rtl ex" "EMU_ARGS=\"-L 16,4\" tools/compare.sh $lsb"
t ls16-4-lssize   full build-ls16-4 "emu rtl sasm conformance/tests/lssize.s conformance/tests/lib" 'EMU_ARGS="-L 16,4" conformance/run.sh lssize'
D='$B/ls4-32'
t ls4-32-examples full build-ls4-32 "emu rtl ex" "EMU_ARGS=\"-L 4,32\" tools/compare.sh $lsc"
t ls4-32-boot     full "build-ls4-32 build-main" "emu rtl $OS" "EMU_ARGS=\"-L 4,32\" tools/test-ls-boot.sh $OS"
D='$B'
t ls64-32-boot    full build-main "emu os" "EMU_ARGS=\"-L 64,32\" RTL=none tools/test-ls-boot.sh $OS"
# two cores and 4 KiB Local Stores (build-f44/): what the formal proofs found
D='build-f44'
t formal-repro    full build-f44 "emu rtl sasm formal/repro/walkreset.s formal/repro/stopstore.s" 'formal/repro/run.sh'
D='$B'

# ---- the WebAssembly builds under node ------------------------------------------------
if command -v node >/dev/null 2>&1 && command -v "${EMCC:-emcc}" >/dev/null 2>&1; then
  t wasm full build-wasm-test "emu sasm ex forth wasm \$B/ws/wsdemo.stx \$B/netrelay \$B/disk-lan.img site/play/net.js site/play/switch.js tools/switch-node.mjs tools/wasm-run.js $OS" 'tools/test-wasm.sh'
else
  skip wasm "needs node and ${EMCC:-emcc}"
fi
if command -v node >/dev/null 2>&1 && command -v "${EMXX:-em++}" >/dev/null 2>&1 && [ "$N" = "${WEB_RTL_CORES:-8}" ]; then
  t wasm-rtl full build-wasm-rtl-test "rtl ex wasmrtl" 'tools/test-wasm-rtl.sh'
else
  skip wasm-rtl "needs node and ${EMXX:-em++}, and NCORES = WEB_RTL_CORES"
fi
