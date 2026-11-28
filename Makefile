# Strata prototype build.
#
#   make            assembler, emulator, RTL simulator
#   make examples   assemble every example
#   make test       every test (tools/tests.sh), several at a time: the gate before a push
#   make test-fast  the fast tier, for the edit-and-test loop; test-mid: the middle tier too;
#                   test-cached: every test not unchanged since it passed; test-changed:
#                   those that what differs from main can reach; test-one T=NAME (doc/testing.md)
#   make test-small the examples and the StrataOS session with 8 overlay map entries
#                   (NXMAP=8, the FPGA configuration; part of make test)
#   make test-nostream  the examples and the conformance suite on an RTL built with
#                   STREAM=0 (every instruction fetched through F0 and F1; part of make test)
#   make test-ls1p  the examples, the conformance suite and the StrataOS session on an
#                   RTL built with LS_1P=1 (one single-port memory per core; part of make test)
#   make test-ls    the examples, lssize.s and StrataOS's refusal with smaller Local
#                   Stores (32/32, 16/4, 4/32 KiB D-LS/I-LS; part of make test)
#   make run        run every example on the RTL simulator, showing its output
#   make run-emu    the same on the C emulator
#   make run-NAME   run one example on the RTL, e.g. make run-mandel
#   make show-NAME  run one example on the emulator and keep its window open
#                   after it halts, e.g. make show-gfx (show-rtl-NAME: the RTL)
#   make boot       boot StrataOS on the emulator and type at its shell
#   make boot-ws    the same, with the window server started at boot (os/files-ws/rc)
#   make boot-wdoom the same, straight into wdoom, the first-person shooter, in a window
#   make boot-demo  boot StrataOS on the emulator with a scripted session
#   make boot-rtl   boot StrataOS on the Verilog simulator (interactive)
#   make boot-rtl-demo  the scripted session on the Verilog simulator
#   make manual     rebuild doc/Strata-Architecture-Reference-Manual.pdf
#   make test-jit   the JIT against the interpreter on every example and Forth
#   make bench      interpreter vs JIT wall time (mandel, gfx, Forth gfx demo)
#   make conformance  the architectural conformance suite on interpreter, JIT and RTL
#   make fuzz       3-way differential fuzzer (SEEDS=N, FIRST=seed)
#   make wasm       the emulator as WebAssembly for the site's play page (emcc)
#   make test-wasm  that build under node against the native interpreter (node, emcc)
#   make wasm-rtl   the RTL simulator for the browser: build/web/strata-rtl.js (verilator, em++)
#   make test-wasm-rtl  that build under node against the native simulator
#   make web-docs   the manual's instruction set and architecture outline as web pages
#   make dbg        strata-dbg, the text debugger (part of `make all`)
#   make debug-NAME debug an example with strata-dbg, e.g. make debug-pipeline
#   make debug-os   boot StrataOS under strata-dbg (StrataOS-aware: info processes, break process NAME)
#   make debug-web  the web debugger against the desktop engine: http://localhost:4444/debug/
#                   (one program per engine: DEBUG_WEB=NAME, default pipeline)
#   make debug-web-os  the same with StrataOS booting (the page's Run menu types at its shell)

CC      ?= cc
CFLAGS  ?= -std=gnu11 -O2 -Wall -Wextra
NCORES  ?= 8
NXMAP   ?= 16
DLS_KIB ?= 64
ILS_KIB ?= 64
# the cores' stream fetch (rtl/strata_core.sv STREAM): 0 fetches every
# instruction in two cycles of its own, the same machine in more cycles
STREAM  ?= 1
# 1: each core's two Local Stores in one single-port memory (rtl/strata_core.sv LS_1P)
LS_1P   ?= 0
# the 1-bit parameters for Verilator, as sized constants (1'b0, 1'b1:
# Verilator 5.032, as in the Pages workflow, rejects a plain 1 for a bit
# parameter); written for a recipe inside sh -c '...'
VBITS = -GSTREAM=1\'"'"'b$(STREAM) -GLS_1P=1\'"'"'b$(LS_1P)

# SDL2 for the framebuffer window, when pkg-config finds it (else -DNO_SDL:
# no window, PRESENT only records frames for -F)
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 2>/dev/null)
SDL_LIBS   := $(shell pkg-config --libs sdl2 2>/dev/null)
ifeq ($(SDL_LIBS),)
SDL_CFLAGS := -DNO_SDL
endif
# the viewer of several machines (make wlan) needs SDL2: built only with it
WLAN_BIN = $(if $(SDL_LIBS),$(BUILD)/strata-wlan)

BUILD   := build
# the builds that take long (the simulators, the WebAssembly modules) go
# through a cache shared by every checkout (tools/build-cache.sh: keyed by
# the contents of their sources and of this file; STRATA_CACHE= turns it off)
CACHED  := ./tools/build-cache.sh
# A rule whose recipe is the variable V (a define) lists $(call recipe-stamp,V)
# among its prerequisites: $(BUILD)/recipe/V, the recipe as make expands it
# when it reads this file ($@ and $< empty), rewritten only when that text
# changes. An edit of the recipe, or of a variable it reads (DISK_ARGS, the
# mkdisk tags), remakes what that rule makes and nothing else, without a
# dependency on this whole file.
define nl


endef
recipe-stamp = $(shell mkdir -p $(BUILD)/recipe; f=$(BUILD)/recipe/$1; \
  printf '%s\n' '$(subst $(nl),\n,$(subst ','\'',$($1)))' >$$f.$$$$; \
  if cmp -s $$f.$$$$ $$f; then rm -f $$f.$$$$; else mv -f $$f.$$$$ $$f; fi)$(BUILD)/recipe/$1
RTL     := rtl/strata_pkg.sv rtl/strata_decode.sv rtl/strata_alu.sv rtl/strata_div.sv rtl/strata_mul.sv \
           rtl/strata_ram.sv rtl/strata_ram1.sv rtl/strata_uart.sv rtl/strata_tu.sv rtl/strata_bus.sv \
           rtl/strata_mem.sv rtl/strata_dev.sv rtl/strata_core.sv rtl/strata_top.sv
EXAMPLES := $(wildcard examples/*.s)
IMAGES  := $(patsubst examples/%.s,$(BUILD)/examples/%.stx,$(EXAMPLES))
PROGS   := $(patsubst examples/%.s,$(BUILD)/prog/%,$(EXAMPLES))
EMU     := $(BUILD)/strata-emu -c $(NCORES)


.PHONY: lan wlan swarm-demo
.PHONY: all examples test-small test-ls test-nostream test-ls1p clean lint run run-emu boot boot-net boot-ws boot-wdoom boot-demo boot-rtl boot-rtl-demo os fpga-images manual

all: $(BUILD)/sasm $(BUILD)/strata-emu $(BUILD)/strata-rtl $(BUILD)/netrelay $(BUILD)/strata-switch $(WLAN_BIN) $(BUILD)/strata-dbg

# the browser's relay to the real network (the play page's "relay" mode): the
# simulators' user-mode NAT behind a small WebSocket server
$(BUILD)/netrelay: tools/netrelay.c common/netnat.h common/wskey.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tools/netrelay.c

# the switch: a network of many machines, simulators (UDP) and pages
# (WebSocket); doc/lan-proposal.md
$(BUILD)/strata-switch: tools/strata-switch.c common/wskey.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tools/strata-switch.c

# the viewer: several machines on a switch's LAN in one window (make wlan),
# their displays shared through files (-g shm:PATH, common/wlan.h); its text
# in the StrataOS body font (os/lib/font/gen_font.py --c)
$(BUILD)/wlan-font.h: os/lib/font/gen_font.py
	@mkdir -p $(BUILD)
	python3 os/lib/font/gen_font.py --c $@
$(BUILD)/strata-wlan: tools/strata-wlan.c common/wlan.h $(BUILD)/wlan-font.h
	$(CC) $(CFLAGS) $(SDL_CFLAGS) -I$(BUILD) -o $@ tools/strata-wlan.c $(SDL_LIBS) -lm

# the text debugger (dbg/): a front-end of strata-emu's debug engine (emu/debug.c)
$(BUILD)/strata-dbg: dbg/strata-dbg.c common/json.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ dbg/strata-dbg.c

$(BUILD)/sasm: asm/sasm.c asm/isa.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ asm/sasm.c

# the JIT (emu/jit/): each backend compiles to nothing on other hosts
JIT_SRC := emu/jit/jit.c emu/jit/jit_arm64.c emu/jit/jit_x86_64.c
# the debug engine (--debug): included by emu/emu.c
DBG_ENGINE := emu/debug.h emu/debug.c emu/debug_sym.c emu/debug_tt.c emu/debug_io.c emu/debug_msg.c common/json.h

$(BUILD)/strata-emu: emu/emu.c $(JIT_SRC) $(DBG_ENGINE) emu/jit/jit.h emu/jit/jit_be.h asm/isa.h common/stx.h common/platform.h common/display.h common/sound.h common/net.h common/netnat.h
	@mkdir -p $(BUILD)
	$(CACHED) "emu $$($(CC) --version | head -1) $(CFLAGS) $(SDL_CFLAGS) $(SDL_LIBS)" -o $@ -i emu -i common -i asm/isa.h -i Makefile -- \
	  $(CC) $(CFLAGS) $(SDL_CFLAGS) -o $@ emu/emu.c $(JIT_SRC) $(SDL_LIBS)

$(BUILD)/strata-rtl: $(RTL) sim/main.cpp common/stx.h common/platform.h common/display.h common/net.h common/netnat.h asm/isa.h
	@mkdir -p $(BUILD)
	$(CACHED) "rtl $$(verilator --version) $$(c++ --version | head -1) $(NCORES) $(NXMAP) $(DLS_KIB) $(ILS_KIB) $(STREAM) $(LS_1P) $(SDL_CFLAGS) $(SDL_LIBS)" \
	  -o $@ -i rtl -i sim -i common -i asm/isa.h -i Makefile -- sh -c '\
	verilator --cc --exe --build -j 0 -O3 --x-assign fast --x-initial fast \
	  -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM \
	  -DSIMULATION -GNCORES=$(NCORES) -GNXMAP=$(NXMAP) -GDLS_KIB=$(DLS_KIB) -GILS_KIB=$(ILS_KIB) $(VBITS) --top-module strata_top \
	  -Mdir $(BUILD)/obj_dir -o strata-rtl \
	  -CFLAGS "-O2 -std=c++17 -DNCORES=$(NCORES) -DNXMAP=$(NXMAP) -DDLS_KIB=$(DLS_KIB) -DILS_KIB=$(ILS_KIB) $(SDL_CFLAGS)" \
	  -LDFLAGS "$(SDL_LIBS)" $(RTL) sim/main.cpp && \
	rm -f $@ && cp $(BUILD)/obj_dir/strata-rtl $@'

lint:
	verilator --lint-only -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM -DSIMULATION --top-module strata_top $(RTL)
	verilator --lint-only -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM --top-module strata_top $(RTL)
	verilator --lint-only -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM -GDLS_KIB=8 -GILS_KIB=4 --top-module strata_top $(RTL)
	verilator --lint-only -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM -GSTREAM=1\'b0 --top-module strata_top $(RTL)
	verilator --lint-only -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM -GLS_1P=1\'b1 --top-module strata_top $(RTL)
	verilator --lint-only -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM -GLS_1P=1\'b1 -GSTREAM=1\'b0 -GDLS_KIB=8 -GILS_KIB=4 --top-module strata_top $(RTL)

$(BUILD)/examples/%.stx: examples/%.s $(BUILD)/sasm $(wildcard examples/lib/*.s)
	@mkdir -p $(BUILD)/examples
	$(BUILD)/sasm -g $(@:.stx=.map) -o $@ $<

examples: $(IMAGES)

# ---- the tests (tools/run-tests.sh runs the list in tools/tests.sh; doc/testing.md)
# test          every test, each one run: the gate before a push
# test-fast     the fast tier, for the edit-and-test loop; results from the cache
# test-mid      the fast and middle tiers; results from the cache
# test-cached   every test; results from the cache
# test-changed  the tests that what differs from BASE (default main) can reach;
#               results from the cache
# test-one      the tests named in T (names or patterns: T="sh vi" T='conf-*')
# test-list     the tests, with tier and command
# A cached result is used when the test has passed with the same inputs (the
# files it reads, by content). JOBS: tests at a time (default: every processor).
.PHONY: test test-fast test-mid test-cached test-changed test-one test-list
BASE ?= main
RUN_TESTS = BUILD=$(BUILD) NCORES=$(NCORES) MAKE="$(MAKE)" EMCC="$(EMCC)" EMXX="$(EMXX)" WEB_RTL_CORES="$(WEB_RTL_CORES)" ./tools/run-tests.sh $(if $(JOBS),-j $(JOBS))
test:
	@$(RUN_TESTS) -t full
test-fast:
	@$(RUN_TESTS) -c -t fast
test-mid:
	@$(RUN_TESTS) -c -t mid
test-cached:
	@$(RUN_TESTS) -c -t full
test-changed:
	@$(RUN_TESTS) -c -g $(BASE)
test-one:
	@$(RUN_TESTS) $(T)
test-list:
	@$(RUN_TESTS) -l

# what the tests need built (the NEEDS of tools/tests.sh); run-tests.sh builds
# them with one make -j
.PHONY: build-main build-lan build-test-disks build-stdb-test build-forth build-small build-nostream build-ls1p build-ls32 build-ls16-4 build-ls4-32 build-f44 \
        build-wasm build-wasm-test build-wasm-rtl-test
build-main: all examples os $(BUILD)/stdb
build-lan: build-main $(BUILD)/disk-lan.img
build-test-disks: $(BUILD)/http-test/disk.img $(BUILD)/isol-test/disk.img $(BUILD)/files-test/disk.img $(BUILD)/forth-test/disk.img $(BUILD)/far-test/disk.img $(BUILD)/paged-test/disk.img
build-stdb-test: $(BUILD)/stdb-test $(BUILD)/stdb-many
build-forth: $(BUILD)/forth.stx

# the small (FPGA) configuration: 8 overlay map entries instead of 16. The
# RTL is built with NXMAP=8 in its own directory and compared with the
# emulator's -X 8 on the examples and a full StrataOS boot and session.
SMALL := $(BUILD)/small
build-small:
	$(MAKE) BUILD=$(SMALL) NXMAP=8 all examples os $(SMALL)/stdb
test-small:
	@$(RUN_TESTS) 'small-*'

# the fetch without the stream (STREAM=0) and one single-port memory for both
# Local Stores (LS_1P=1): RTLs built that way in their own directories
NOSTREAM := $(BUILD)/nostream
LS1P     := $(BUILD)/ls1p
build-nostream:
	$(MAKE) BUILD=$(NOSTREAM) STREAM=0 all examples
build-ls1p:
	$(MAKE) BUILD=$(LS1P) LS_1P=1 all examples os $(LS1P)/stdb
test-nostream:
	@$(RUN_TESTS) 'nostream-*'
test-ls1p:
	@$(RUN_TESTS) 'ls1p-*'

# smaller Local Stores (DLS_KIB / ILS_KIB, the emulator's -L): RTLs built
# with 32/32, 16/4 and 4/32 KiB (D-LS/I-LS) in their own directories,
# compared with the emulator on every example that fits (32/32: all of them;
# 16/4 and 4/32: those whose data and stack, and code, fit), on
# conformance/tests/lssize.s (which needs a 16 KiB D-LS: the harness's
# signature buffer), and on StrataOS refusing the machine (it needs 64 KiB of
# each; 64/32, which the kernel itself refuses, on the emulator only).
# Last, with 4/4 KiB and two cores (build-f44/): the two programs that
# reproduce what the formal proofs found (formal/FINDINGS.md F1, F2), emulator
# against RTL.
LSA := $(BUILD)/ls32
LSB := $(BUILD)/ls16-4
LSC := $(BUILD)/ls4-32
build-ls32:
	$(MAKE) BUILD=$(LSA) DLS_KIB=32 ILS_KIB=32 all examples
build-ls16-4:
	$(MAKE) BUILD=$(LSB) DLS_KIB=16 ILS_KIB=4 all examples
build-ls4-32:
	$(MAKE) BUILD=$(LSC) DLS_KIB=4 ILS_KIB=32 all examples
build-f44:
	$(MAKE) BUILD=build-f44 NCORES=2 DLS_KIB=4 ILS_KIB=4 build-f44/sasm build-f44/strata-emu build-f44/strata-rtl
test-ls:
	@$(RUN_TESTS) 'ls*' formal-repro

run: all examples
	@for img in $(IMAGES); do \
	  printf '\n==== %s (RTL) ====\n' $$(basename $$img .stx); \
	  $(BUILD)/strata-rtl $$img 2>&1; \
	done

run-emu: all examples
	@for img in $(IMAGES); do \
	  printf '\n==== %s (emulator) ====\n' $$(basename $$img .stx); \
	  $(EMU) $$img 2>&1; \
	done

run-%: $(BUILD)/strata-rtl $(BUILD)/examples/%.stx
	@$(BUILD)/strata-rtl $(BUILD)/examples/$*.stx

# show-rtl-% comes first: older makes take the first pattern that matches
show-rtl-%: $(BUILD)/strata-rtl $(BUILD)/examples/%.stx
	@$(BUILD)/strata-rtl -H $(BUILD)/examples/$*.stx

show-%: $(BUILD)/strata-emu $(BUILD)/examples/%.stx
	@$(EMU) -T real -H $(BUILD)/examples/$*.stx

# ---- the debuggers (emu/debug.c, dbg/, site/debug/) --------------------------
# Deterministic runs (-T virtual) keep a history for time travel; -J is for
# fast continues (ff), which catch up unrecorded. The OS targets open the
# window when the guest draws (ws).
.PHONY: dbg debug-os debug-web debug-web-os test-dbg
dbg: $(BUILD)/strata-dbg $(BUILD)/strata-emu

debug-%: $(BUILD)/strata-dbg $(BUILD)/strata-emu $(BUILD)/examples/%.stx
	@$(BUILD)/strata-dbg -c $(NCORES) -J -T virtual $(BUILD)/examples/$*.stx

debug-os: $(BUILD)/strata-dbg $(BUILD)/strata-emu os
	@cp $(BUILD)/disk.img $(BUILD)/disk-run.img
	@$(BUILD)/strata-dbg -c 8 -J -T virtual -d $(BUILD)/disk-run.img --os $(BUILD) $(BUILD)/bootrom.stx

debug-web-os: $(BUILD)/strata-emu os
	@cp $(BUILD)/disk.img $(BUILD)/disk-run.img
	@$(BUILD)/strata-emu -c 8 -J -T virtual -d $(BUILD)/disk-run.img --os $(BUILD) --debug 4444 --www site $(BUILD)/bootrom.stx

DEBUG_WEB ?= pipeline
debug-web: $(BUILD)/strata-emu $(BUILD)/examples/$(DEBUG_WEB).stx
	@$(BUILD)/strata-emu -c 4 -J -T virtual -g none --debug 4444 --www site $(BUILD)/examples/$(DEBUG_WEB).stx

test-dbg: $(BUILD)/strata-dbg $(BUILD)/strata-emu examples os
	BUILD=$(BUILD) ./tools/test-dbg.sh

# ---- firmware, OS and disk image -------------------------------------------
OS_FILES := $(wildcard os/files/*)

STDB_LIB := tools/stdb/store.c tools/stdb/fsl.c
STDB_HDR := tools/stdb/stdb.h tools/stdb/fsl.h
# mkdisk writes the store format (doc/strata-fs-proposal.md): tools/stdb
$(BUILD)/mkdisk: $(STDB_LIB) $(STDB_HDR) tools/stdb/mkdisk.c common/stx.h asm/isa.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(STDB_LIB) tools/stdb/mkdisk.c

$(BUILD)/bootrom.stx: firmware/bootrom.s firmware/fw.s $(BUILD)/sasm
	$(BUILD)/sasm -g $(BUILD)/bootrom.map -o $@ firmware/bootrom.s

$(BUILD)/kernel.stx: os/kernel.s $(wildcard os/kunits/*.s) firmware/fw.s $(BUILD)/sasm
	$(BUILD)/sasm -g $(BUILD)/kernel.map -o $@ os/kernel.s

# StrataOS 0.1 disk contents:
#   servers (os/servers/*.s): proc dev fs blk db tty pipe
#   programs written against os/lib/sys.s (os/progs/*.s, except as and units)
#   the examples, assembled to run as bare-metal programs (code at
#   I-LS 0x8000); clock and gfx are left out: they need the device root
#   capability, which only the dev server holds
#   as and units, and sources for the assembler inside StrataOS (programs
#   have no .include, so includes are expanded here)
OS_EXCLUDE := clock gfx
OS_EXAMPLES := $(filter-out $(OS_EXCLUDE),$(patsubst examples/%.s,%,$(EXAMPLES)))
PROGS   := $(patsubst %,$(BUILD)/prog/%,$(OS_EXAMPLES))
SERVERS := proc dev fs blk db tty pipe net
UTILS   := sh ls cat rm df ps free uptime date devs hexdump cores sched seq grep wc upper spin tag tags cp mv touch guest
# (the server db is built to sys/: build/prog/db is the program db, which shows
# the store's trees; on the disk they are /sys/db and /bin/db)
SPROGS  := $(patsubst $(BUILD)/prog/db,$(BUILD)/sys/db,$(patsubst %,$(BUILD)/prog/%,$(SERVERS)))
UPROGS  := $(patsubst %,$(BUILD)/prog/%,$(UTILS))
# the network programs (os/servers/net.s is the server): no sources on the disk
NETUTILS := ping nc tcpecho ifconfig netstat host httpd lan at on greet greetd rcat
NPROGS  := $(patsubst %,$(BUILD)/prog/%,$(NETUTILS))
# swarm (os/servers/swarm.s: messages between machines, doc/swarm-proposal.md)
# is a server started by rc, found in /bin; at, on and greet call it
$(BUILD)/prog/swarm: os/servers/swarm.s os/lib/srv.s
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -g $@.map -o $@ $<
$(BUILD)/prog/at $(BUILD)/prog/on $(BUILD)/prog/greet $(BUILD)/prog/rcat: os/lib/swarmc.s
$(BUILD)/prog/greetd: os/lib/srv.s
USRCS   := $(patsubst %,$(BUILD)/src/%.s,$(filter-out guest,$(UTILS)))  # guest: binary on the disk, source kept off /src (unchanged listing)
EXSRCS  := $(patsubst %,$(BUILD)/src/%.s,$(OS_EXAMPLES))
SRCS    := $(EXSRCS) $(BUILD)/src/as.s $(BUILD)/src/units.s

# (every program also gets a debug map, PROG.map next to it: strata-dbg --os)
$(BUILD)/prog/%: examples/%.s $(BUILD)/sasm $(wildcard examples/lib/*.s)
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -g $@.map -o $@ $<

$(BUILD)/prog/fs: os/servers/fsunits.s os/servers/fsops.s os/servers/fsattr.s os/servers/dbcall.s os/servers/stutil.s
$(BUILD)/sys/db: os/servers/db.s os/servers/store.s os/servers/storew.s os/servers/sblob.s os/servers/dbsnap.s os/servers/dbprog.s os/servers/stutil.s os/lib/srv.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/sys
	$(BUILD)/sasm -T 0x8000 -r -n -g $@.map -o $@ $<
$(filter $(BUILD)/prog/%,$(SPROGS)): $(BUILD)/prog/%: os/servers/%.s os/lib/sys.s os/lib/srv.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -g $@.map -o $@ $<

# db: looks into the store on the disk (os/lib/stview.s; wdb is its window)
DBPROGS := $(BUILD)/prog/db $(BUILD)/prog/snap $(BUILD)/prog/attr $(BUILD)/prog/fsck
$(BUILD)/prog/db: os/lib/stview.s os/lib/kv.s
$(BUILD)/prog/fsck: os/lib/stview.s
$(UPROGS) $(NPROGS) $(DBPROGS): $(BUILD)/prog/%: os/progs/%.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -g $@.map -o $@ $<

# guest OS images: bare STX (no "SYS2", no system library), booted as a guest
GUESTS  := gdemo ghostile
GUESTIMG := $(patsubst %,$(BUILD)/guest/%,$(GUESTS))
$(GUESTIMG): $(BUILD)/guest/%: os/guests/%.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/guest
	$(BUILD)/sasm -g $@.map -o $@ $<
# the bare-metal Forth as a guest (lang/forth/guest/ over lang/forth/bare/):
# the disk file forth.g, tagged guest and forth, which `guest forth` finds (the
# name forth is the StrataOS program's)
FORTH_GUEST_SRC := lang/forth/forth.s $(wildcard lang/forth/bare/*.s) $(wildcard lang/forth/guest/*.s)
FORTH_GUEST_FS  := lang/forth/core.fs lang/forth/tools.fs lang/forth/see.fs lang/forth/guest/start.fs
$(BUILD)/forth-guest/corefs.s: $(FORTH_GUEST_FS)
	@mkdir -p $(BUILD)/forth-guest
	$(FORTH_EMBED) $(FORTH_GUEST_FS) > $@
$(BUILD)/guest/forth.g: $(FORTH_GUEST_SRC) $(BUILD)/forth-guest/corefs.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/guest
	$(BUILD)/sasm -I lang/forth/guest -I lang/forth/bare -I $(BUILD)/forth-guest -g $(BUILD)/guest/forth.map -o $@ lang/forth/forth.s
FORTH_GUEST := $(BUILD)/guest/forth.g
# StrataOS itself as a guest (`guest -p strataos 6 24`): the kernel and a RAM
# disk with the servers and a few programs, one image (tools/mkguestos.py)
GOS_PROGS := proc dev fs blk db tty pipe sh ls cat rm cp mv touch ps cores free uptime seq grep wc hello tag tags df
GOS_FILES := os/guests/strataos/rc os/guests/strataos/motd $(patsubst %,$(BUILD)/prog/%,$(filter-out db,$(GOS_PROGS))) $(BUILD)/sys/db
define GOSDISK_CMD
@mkdir -p $(BUILD)/guest-os
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx -b 6144 -t etc os/guests/strataos/rc -t doc os/guests/strataos/motd \
  -t sys $(patsubst %,$(BUILD)/prog/%,proc dev fs blk) $(BUILD)/sys/db $(patsubst %,$(BUILD)/prog/%,tty pipe) -t bin $(patsubst %,$(BUILD)/prog/%,$(filter-out proc dev fs blk db tty pipe,$(GOS_PROGS)))
endef
$(BUILD)/guest-os/disk.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(GOS_FILES) $(call recipe-stamp,GOSDISK_CMD)
	$(GOSDISK_CMD)
$(BUILD)/guest/strataos.g: tools/mkguestos.py $(BUILD)/kernel.stx $(BUILD)/guest-os/disk.img
	@mkdir -p $(BUILD)/guest
	python3 tools/mkguestos.py $(BUILD)/kernel.stx $(BUILD)/guest-os/disk.img $@
GOS_GUEST := $(BUILD)/guest/strataos.g

# untag is tag under another name (it looks at the name it was started by)
$(BUILD)/prog/untag: $(BUILD)/prog/tag
	cp $< $@
	cp $<.map $@.map

# retag too (it replaces a file's tags)
$(BUILD)/prog/retag: $(BUILD)/prog/tag
	cp $< $@
	cp $<.map $@.map

# the window server and its clients (os/ws/, os/lib/gfx.s, os/lib/wsclient.s)
WSPROGS := $(patsubst %,$(BUILD)/prog/%,ws term wmandel wclock wdb)
$(BUILD)/prog/wdb: os/lib/stview.s
$(WSPROGS): $(BUILD)/prog/%: os/progs/%.s $(wildcard os/ws/*.s) os/lib/gfx.s os/lib/font/font.s os/lib/wsclient.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -I os/ws -I os/lib -g $@.map -o $@ $<

# wdoom, the first-person shooter in a window (os/progs/wdoom.s, os/progs/wdoom/):
# the program, and its data file, which tools/wdoom-assets.py makes from a
# Freedoom checkout (the converted file is in the tree: os/progs/wdoom/wdoom.dat)
WDOOM_DAT := os/progs/wdoom/wdoom.dat
$(BUILD)/prog/wdoom: os/progs/wdoom.s $(wildcard os/progs/wdoom/*.s) os/lib/wsclient.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -I os/lib -g $@.map -o $@ $<

# kira, Princess Kira's games in a window (os/progs/kira.s, os/progs/kira/): the
# program, and its data file, which tools/kira-assets.py makes from the art
# that tools/kira-art.py draws into os/progs/kira/art (the converted file is
# in the tree: os/progs/kira/kira.dat; `make kira-dat` makes both again)
KIRA_DAT := os/progs/kira/kira.dat
$(BUILD)/prog/kira: os/progs/kira.s $(wildcard os/progs/kira/*.s) os/progs/wdoom/sound.s os/lib/wsclient.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -I os/lib -g $@.map -o $@ $<

.PHONY: kira-dat
kira-dat:
	python3 tools/kira-art.py
	python3 tools/kira-assets.py

# sushi, SushiBelt, a conveyor-belt sushi bar in a window (os/progs/sushi.s,
# os/progs/sushi/): the program, and its data file, which tools/sushi-assets.py
# makes from the art that tools/sushi-art.py draws into os/progs/sushi/art (the
# converted file is in the tree: os/progs/sushi/sushi.dat; `make sushi-dat`
# makes both again)
SUSHI_DAT := os/progs/sushi/sushi.dat
$(BUILD)/prog/sushi: os/progs/sushi.s $(wildcard os/progs/sushi/*.s) os/progs/wdoom/sound.s os/lib/wsclient.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -I os/lib -g $@.map -o $@ $<

.PHONY: sushi-dat
sushi-dat:
	python3 tools/sushi-art.py
	python3 tools/sushi-assets.py

# plat, a city-building game in a window (os/progs/plat.s, os/progs/plat/): the
# program, and its data file, which tools/plat-assets.py makes from the art
# that tools/plat-art.py draws into os/progs/plat/art (the converted file is
# in the tree: os/progs/plat/plat.dat; `make plat-dat` makes both again)
PLAT_DAT := os/progs/plat/plat.dat
$(BUILD)/prog/plat: os/progs/plat.s $(wildcard os/progs/plat/*.s) os/progs/wdoom/sound.s os/lib/wsclient.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -I os/lib -g $@.map -o $@ $<

.PHONY: plat-dat
plat-dat:
	python3 tools/plat-art.py
	python3 tools/plat-assets.py

# vi, the editor: its keyword tables come from the assembler, the Forth README,
# the site's highlighter and cc's keywords and headers (tools/vi-syntax.py
# writes them as an include)
$(BUILD)/vi-syntax.s: tools/vi-syntax.py tools/web-code.py asm/sasm.c lang/forth/README.md site/hl.js \
                      lang/cc/cc.c $(wildcard lang/cc/lib/include/*.h)
	@mkdir -p $(BUILD)
	python3 tools/vi-syntax.py $@

# the same tables for the Forth port, lang/forth/vi.fs, as Forth source (a disk file next to it)
$(BUILD)/forth-os/vi-syntax.fs: tools/vi-syntax.py tools/web-code.py asm/sasm.c lang/forth/README.md site/hl.js os/progs/vi.s \
                                lang/cc/cc.c $(wildcard lang/cc/lib/include/*.h)
	@mkdir -p $(BUILD)/forth-os
	python3 tools/vi-syntax.py $@

# the Forth ports of os/progs (lang/forth/progs/*.fs) and their library, packed into
# one disk file (the directory had room for 128 files when they were written) behind a loader, lang/forth/progs.fs
FORTH_PROGS := lang/forth/sys.fs $(sort $(wildcard lang/forth/progs/*.fs))
$(BUILD)/forth-os/progs.pk: tools/forth-pack.py lang/forth/progs.fs $(FORTH_PROGS)
	@mkdir -p $(BUILD)/forth-os
	python3 tools/forth-pack.py -o $@ lang/forth/progs.fs $(FORTH_PROGS) untag.fs=tag.fs retag.fs=tag.fs

$(BUILD)/prog/vi: os/progs/vi.s os/lib/sys.s $(BUILD)/vi-syntax.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -I $(BUILD) -o $@ $<

# nav, the file navigator
$(BUILD)/prog/nav: os/progs/nav.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -g $@.map -o $@ $<

$(BUILD)/prog/units: os/progs/units.s examples/lib/print.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -g $@.map -o $@ $<

$(BUILD)/prog/as: os/progs/as.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -g $@.map -o $@ $<

# the C compiler (lang/cc/, DESIGN.md section 6):
#   cc.lib      what compiled programs are made with: the run-time library
#               (assembled at fixed addresses), the table of its exported names
#               and the headers (lang/cc/lib/mklib.py packs them)
#   strata-cc   cc.c, the compiler, built for this machine (lang/cc/host/): the
#               cross compiler
#   prog/cc     cc.c compiled by strata-cc: the compiler inside StrataOS. It is
#               larger than an image may be, so its code units are a second
#               file, cc.u, which its start-up code loads
#   prog/cc0    cc.s, the bootstrap compiler in Strata assembly, and cc0.lib,
#               cc.lib plus cc0's own code units. make test-cc-boot compiles
#               cc.c with it inside StrataOS and checks that the result,
#               compiling cc.c again, gives prog/cc byte for byte
CC_SRC  := $(wildcard lang/cc/*.s) lang/cc/lib/rt.s
CC_HDRS := $(sort $(wildcard lang/cc/lib/include/*.h))
CC_LIBIN := $(BUILD)/cc/libc.stx $(BUILD)/cc/libc.map lang/cc/lib/libc.s $(CC_HDRS) $(BUILD)/cc/asm.tab
# library functions in C (lang/cc/lib/src/README.md): only cc has them
CC_LIBSRC := $(sort $(wildcard lang/cc/lib/src/*.c))
# the instruction table of asm("..."), made from the assembler itself
$(BUILD)/cc/asm.tab: lang/cc/lib/mkasm.py asm/sasm.c $(BUILD)/sasm
	@mkdir -p $(BUILD)/cc
	python3 lang/cc/lib/mkasm.py $(BUILD)/sasm asm/sasm.c $@
$(BUILD)/cc/libc.stx: lang/cc/lib/libc.s lang/cc/lib/rt.s lang/cc/lib/fp.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/cc
	$(BUILD)/sasm -T 0x8000 -r -n -I lang/cc/lib -g $(BUILD)/cc/libc.map -o $@ lang/cc/lib/libc.s
$(BUILD)/cc/cc.lib: $(BUILD)/cc/libc.stx lang/cc/lib/mklib.py $(CC_HDRS) $(BUILD)/cc/asm.tab $(CC_LIBSRC)
	python3 lang/cc/lib/mklib.py $@ $(CC_LIBIN) $(CC_LIBSRC)
$(BUILD)/strata-cc: lang/cc/cc.c lang/cc/host/host.c lang/cc/host/strata.h
	@mkdir -p $(BUILD)
	$(CC) -O2 -w -Ilang/cc/host -o $@ lang/cc/cc.c lang/cc/host/host.c
# ---- Stratalk (lang/stratalk): the VM, a StrataOS program, and its image ----------
STRATALK_VM := lang/stratalk/vm.s $(wildcard lang/stratalk/vm-*.s)
STRATALK_ST := $(addprefix lang/stratalk/kernel/,$(shell sed -e 's/\#.*//' lang/stratalk/kernel/LOAD))
STRATALK_EX := $(sort $(wildcard lang/stratalk/examples/*.st))
STRATALK_DISK := $(BUILD)/prog/stratalk $(BUILD)/stratalk/stratalk.image $(STRATALK_ST) $(STRATALK_EX)
$(BUILD)/prog/stratalk: $(STRATALK_VM) os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -I lang/stratalk -g $(BUILD)/prog/stratalk.map -o $@ lang/stratalk/vm.s
$(BUILD)/stratalk/stratalk.image: $(STRATALK_ST) lang/stratalk/kernel/LOAD $(wildcard lang/stratalk/host/*.py)
	@mkdir -p $(BUILD)/stratalk
	python3 lang/stratalk/host/stratalk.py build -o $@ lang/stratalk/kernel/LOAD

$(BUILD)/prog/cc: $(BUILD)/strata-cc $(BUILD)/cc/cc.lib lang/cc/cc.c
	@mkdir -p $(BUILD)/prog
	CC_LIB=$(BUILD)/cc/cc.lib $(BUILD)/strata-cc -p -n -h 0 -o $@ lang/cc/cc.c
	@test -f $@.u
$(BUILD)/prog/cc.u: $(BUILD)/prog/cc
	@touch $@
# sasm assembles the whole bootstrap compiler into one image; mklib.py splits
# it: the program cc0 keeps the Local Store sections, its code units go into
# cc0.lib
$(BUILD)/cc/cc-full.stx: $(CC_SRC) $(BUILD)/sasm lang/cc/tests/check-units.py
	@mkdir -p $(BUILD)/cc $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -I lang/cc -g $(BUILD)/prog/cc0.map -o $@ lang/cc/cc.s
	python3 lang/cc/tests/check-units.py $@
$(BUILD)/prog/cc0: $(BUILD)/cc/cc0.lib
	@touch $@
$(BUILD)/cc/cc0.lib: $(BUILD)/cc/cc-full.stx $(BUILD)/cc/libc.stx lang/cc/lib/mklib.py $(CC_HDRS) $(BUILD)/cc/asm.tab
	python3 lang/cc/lib/mklib.py --cc $(BUILD)/cc/cc-full.stx $(BUILD)/prog/cc0 $@ $(CC_LIBIN)

# Stralog: assembled whole, then split into the program and its code units
# (lang/stralog/mkimg.py, which also checks that no jump leaves its unit)
STRALOG_SRC := $(wildcard lang/stralog/*.s) os/lib/sys.s
$(BUILD)/stralog/atoms.s: lang/stralog/mkatoms.py
	@mkdir -p $(BUILD)/stralog
	python3 lang/stralog/mkatoms.py $@
$(BUILD)/stralog/bootpl.s: lang/stralog/boot.pl lang/stralog/mkboot.py
	@mkdir -p $(BUILD)/stralog
	python3 lang/stralog/mkboot.py lang/stralog/boot.pl > $@
$(BUILD)/stralog/stralog.stx: $(STRALOG_SRC) $(BUILD)/stralog/atoms.s $(BUILD)/stralog/bootpl.s $(BUILD)/sasm
	$(BUILD)/sasm -T 0x8000 -r -n -I lang/stralog -I $(BUILD)/stralog -g $(BUILD)/stralog/stralog.map -o $@ lang/stralog/stralog.s
$(BUILD)/prog/stralog: $(BUILD)/stralog/stralog.stx lang/stralog/mkimg.py
	@mkdir -p $(BUILD)/prog
	python3 lang/stralog/mkimg.py $< $(BUILD)/stralog/stralog.map $@ $(BUILD)/prog/stralog.u
$(BUILD)/prog/stralog.u: $(BUILD)/prog/stralog
	@touch $@

# Every source on the disk carries a copy of the library after the program.
define USRC_CMD
@mkdir -p $(BUILD)/src
grep -v '^[[:space:]]*\.include' $< > $@
cat os/lib/sys.s >> $@
endef
$(USRCS): $(BUILD)/src/%.s: os/progs/%.s os/lib/sys.s $(call recipe-stamp,USRC_CMD)
	$(USRC_CMD)

# vi's source: its two includes (at the top: their labels come first) in place
define VISRC_CMD
@mkdir -p $(BUILD)/src
awk '/^[[:space:]]*\.include "\.\.\/lib\/sys\.s"/ { system("cat os/lib/sys.s"); next } \
     /^[[:space:]]*\.include "vi-syntax\.s"/ { system("cat $(BUILD)/vi-syntax.s"); next } { print }' $< > $@
endef
$(BUILD)/src/vi.s: os/progs/vi.s os/lib/sys.s $(BUILD)/vi-syntax.s $(call recipe-stamp,VISRC_CMD)
	$(VISRC_CMD)

# (the examples, units and as are built with -r -n: their sources end with
# .resident and .near, so that `as`, which has no command line, assembles
# them the same way inside StrataOS)
RN_LINES := '        .resident                       ; no paged code (sasm -r)\n        .near                           ; no far data (sasm -n)\n'
define EXSRC_CMD
@mkdir -p $(BUILD)/src
grep -v '^[[:space:]]*\.include' $< > $@
cat examples/lib/print.s >> $@
printf $(RN_LINES) >> $@
endef
$(BUILD)/src/units.s: os/progs/units.s examples/lib/print.s $(call recipe-stamp,EXSRC_CMD)
	$(EXSRC_CMD)

$(BUILD)/src/%.s: examples/%.s examples/lib/print.s $(call recipe-stamp,EXSRC_CMD)
	$(EXSRC_CMD)

define ASSRC_CMD
@mkdir -p $(BUILD)/src
cp $< $@
printf $(RN_LINES) >> $@
endef
$(BUILD)/src/as.s: os/progs/as.s $(call recipe-stamp,ASSRC_CMD)
	$(ASSRC_CMD)

# Strata Forth as a StrataOS program (its rules are in the Forth section below):
# `forth`, the files it loads on demand (tools.fs, see.fs), core.fs to read, the demos
FORTH_DISK := $(BUILD)/prog/forth lang/forth/core.fs lang/forth/tools.fs lang/forth/see.fs \
              $(wildcard lang/forth/demos/*.fs)
# the network words (loaded on demand, like tools.fs) and the web server built on them
FORTH_DISK += lang/forth/net.fs lang/forth/udp.fs lang/forth/lan.fs lang/forth/httpd.fs lang/forth/httpd-ps.fs
# the editor, with its keyword tables
FORTH_DISK += lang/forth/vi.fs lang/forth/vi-text.fs lang/forth/vi-edit.fs $(BUILD)/forth-os/vi-syntax.fs
# the ports of os/progs, with their library and loader: one file
FORTH_DISK += $(BUILD)/forth-os/progs.pk

# the C compiler: cc and its code units, cc.lib; the bootstrap compiler cc0
# with cc0.lib; the compiler's source, so that it can be compiled on the
# machine (cc0 -p -h 0 -o cc1 /src/cc.c); and some C programs to try
CC_DISK := $(BUILD)/prog/cc $(BUILD)/prog/cc.u $(BUILD)/cc/cc.lib $(BUILD)/prog/cc0 $(BUILD)/cc/cc0.lib
CC_SRCS := lang/cc/cc.c $(sort $(wildcard lang/cc/examples/*.c))
# the bootstrap compiler's assembly and its runtime (lib/*.s), under /src/cc
CC_ASRCS := lang/cc/cc.s $(sort $(wildcard lang/cc/cc-*.s)) $(sort $(wildcard lang/cc/lib/*.s))
DISK_FILES := $(OS_FILES) $(SPROGS) $(UPROGS) $(DBPROGS) $(NPROGS) $(BUILD)/prog/swarm $(BUILD)/prog/untag $(BUILD)/prog/retag $(WSPROGS) $(PROGS) $(BUILD)/prog/as $(CC_DISK) $(CC_SRCS) $(CC_ASRCS) \
              $(BUILD)/prog/units $(BUILD)/prog/vi $(BUILD)/prog/nav $(SRCS) $(USRCS) $(BUILD)/src/vi.s $(FORTH_DISK)

# The same files with their tags (mkdisk -t TAGS applies to the files after it).
# A file's directory is the set of its tags: `ls /bin` lists the files tagged
# bin and nothing else, `ls /src/demo` those tagged src and demo (a
# subdirectory of /src). Programs are looked for in /bin.
DISK_ARGS := -t doc $(filter-out %/rc %/resolv,$(OS_FILES)) -t etc $(filter %/rc %/resolv,$(OS_FILES)) \
             -t sys $(SPROGS) -t bin $(UPROGS) $(DBPROGS) $(BUILD)/prog/untag $(BUILD)/prog/retag -t bin $(NPROGS) $(BUILD)/prog/swarm $(WSPROGS) \
             $(PROGS) $(BUILD)/prog/as $(BUILD)/prog/units $(BUILD)/prog/vi $(BUILD)/prog/nav \
             -t src,demo $(EXSRCS) -t src $(BUILD)/src/as.s $(BUILD)/src/units.s $(USRCS) $(BUILD)/src/vi.s \
             -t bin $(BUILD)/prog/forth -t forth lang/forth/core.fs lang/forth/tools.fs lang/forth/see.fs \
             lang/forth/vi.fs lang/forth/vi-text.fs lang/forth/vi-edit.fs $(BUILD)/forth-os/vi-syntax.fs \
             $(BUILD)/forth-os/progs.pk \
             $(wildcard lang/forth/demos/*.fs) \
             lang/forth/net.fs lang/forth/udp.fs lang/forth/lan.fs lang/forth/httpd-ps.fs lang/forth/httpd.fs
# kira and its data (tagged ws: the program opens /ws/kira.dat)
DISK_FILES += $(BUILD)/prog/kira $(KIRA_DAT)
DISK_ARGS  += -t bin $(BUILD)/prog/kira -t ws $(KIRA_DAT)

# sushi and its data (tagged ws: the program opens /ws/sushi.dat)
DISK_FILES += $(BUILD)/prog/sushi $(SUSHI_DAT)
DISK_ARGS  += -t bin $(BUILD)/prog/sushi -t ws $(SUSHI_DAT)

# plat and its data (tagged ws: the program opens /ws/plat.dat)
DISK_FILES += $(BUILD)/prog/plat $(PLAT_DAT)
DISK_ARGS  += -t bin $(BUILD)/prog/plat -t ws $(PLAT_DAT)

# wdoom and its data (tagged ws: the program opens /ws/wdoom.dat)
DISK_FILES += $(BUILD)/prog/wdoom $(WDOOM_DAT)
DISK_ARGS  += -t bin $(BUILD)/prog/wdoom -t ws $(WDOOM_DAT)
# the web site httpd serves (index.html at /, the stylesheet of every page)
WWW_FILES  := $(wildcard os/www/*)
DISK_FILES += $(WWW_FILES)
DISK_ARGS  += -t www $(WWW_FILES)
DISK_ARGS  += -t bin $(CC_DISK) -t src $(CC_SRCS) -t src,cc $(CC_ASRCS)
# Stratalk: the VM, its image, and the kernel's sources (lang/stratalk)
DISK_FILES += $(STRATALK_DISK)
DISK_ARGS  += -t bin $(BUILD)/prog/stratalk -t stratalk $(BUILD)/stratalk/stratalk.image $(STRATALK_ST) -t stratalk,examples $(STRATALK_EX)
# Stralog, the Prolog (lang/stralog): the program, its code units, the examples
STRALOG_PL := $(sort $(wildcard lang/stralog/examples/*.pl))
STRALOG_ISO := $(sort $(wildcard lang/stralog/tests/iso/*.pl))
DISK_FILES += $(BUILD)/prog/stralog $(BUILD)/prog/stralog.u $(STRALOG_PL) $(STRALOG_ISO)
DISK_ARGS  += -t bin $(BUILD)/prog/stralog $(BUILD)/prog/stralog.u -t stralog $(STRALOG_PL) -t stralog,iso $(STRALOG_ISO)

define DISK_CMD
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_ARGS) -t guest $(GUESTIMG) $(FORTH_GUEST) $(GOS_GUEST)
endef
$(BUILD)/disk.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) $(GUESTIMG) $(FORTH_GUEST) $(GOS_GUEST) $(call recipe-stamp,DISK_CMD)
	$(DISK_CMD)

os: $(BUILD)/bootrom.stx $(BUILD)/disk.img $(BUILD)/msgops.txt

# the debugger's table of StrataOS's messages (strata-emu --os $(BUILD)), from
# the same specifications as the site's and the manual's
$(BUILD)/msgops.txt: tools/osspec.py os/spec/*.toml os/lib/sys.s
	python3 tools/osspec.py --table $@

# the same disk with an rc that starts the window server (make boot-ws)
DISK_WS_ARGS := $(subst os/files/rc,os/files-ws/rc,$(DISK_ARGS))

define DISKWS_CMD
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_WS_ARGS)
endef
$(BUILD)/disk-ws.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) os/files-ws/rc $(call recipe-stamp,DISKWS_CMD)
	$(DISKWS_CMD)

# ... and with one that starts the window server with wdoom in it (make boot-wdoom)
DISK_WDOOM_ARGS := $(subst os/files/rc,os/files-wdoom/rc,$(DISK_ARGS))

define DISKWDOOM_CMD
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_WDOOM_ARGS)
endef
$(BUILD)/disk-wdoom.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) os/files-wdoom/rc $(call recipe-stamp,DISKWDOOM_CMD)
	$(DISKWDOOM_CMD)

# ... and the disks of a LAN's machines (make lan, make wlan): the network
# server started at boot (its address from the switch), so every machine
# answers from the start, and swarm (messages between machines) with an
# /etc/exports that serves files read-only, `on` and greetd to the LAN
# (doc/swarm-proposal.md, decision 5); then the shell, or the window server
DISK_LAN_ARGS := $(subst os/files/rc,os/files-lan/rc,$(DISK_ARGS)) -t etc os/files-lan/exports
define DISKLAN_CMD
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_LAN_ARGS)
endef
$(BUILD)/disk-lan.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) os/files-lan/rc os/files-lan/exports $(call recipe-stamp,DISKLAN_CMD)
	$(DISKLAN_CMD)
DISK_WLAN_ARGS := $(subst os/files/rc,os/files-wlan/rc,$(DISK_ARGS)) -t etc os/files-lan/exports
define DISKWLAN_CMD
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_WLAN_ARGS)
endef
$(BUILD)/disk-wlan.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) os/files-wlan/rc os/files-lan/exports $(call recipe-stamp,DISKWLAN_CMD)
	$(DISKWLAN_CMD)

# the emulator boots StrataOS with 12 cores and the sound device (-a: the RTL
# has none, so the sessions compared with it run without); the RTL with NCORES
BOOT_EMU := $(BUILD)/strata-emu -c 12 -a
# the network of the interactive boots: the real one through the emulator's
# user-mode NAT (common/netnat.h), with the guest's web servers reachable
# from the host: http://localhost:8080/ (httpd, port 80) and :8000 (Forth's
# httpd.fs). A busy host port is reported and skipped. `make boot
# BOOT_NET="-N peer"` for the offline test peer instead.
BOOT_NET ?= -N nat,fwd=8080:80,fwd=8000:8000

boot: $(BUILD)/strata-emu os
	@cp $(BUILD)/disk.img $(BUILD)/disk-run.img
	@$(BOOT_EMU) $(BOOT_NET) -d $(BUILD)/disk-run.img $(BUILD)/bootrom.stx

boot-net: boot

# a LAN of N StrataOS machines on a switch (tools/lan.sh: tmux windows, disks
# kept in build/lan/): make lan [N=3] [NAT=1] [WITH_RTL=1] [WIN=1] [FRESH=1 | KEEP=1]
N ?= 3
# the same LAN in one window: strata-wlan starts the switch and N machines,
# each booting into the window server, tiled (or a window each: WINDOWS=1);
# keys and shortcuts in tools/strata-wlan.c. make wlan [N=4] [NAT=1] [WITH_RTL=1]
# [FRESH=1 | KEEP=1] [ZOOM=fit|PERCENT] (each machine's disk is copied again when
# the OS's disk has changed since; KEEP=1 keeps the old ones, FRESH=1 always copies)
WN ?= 4
# (12 cores, as make boot: the window server and the network server need them)
LAN_CORES ?= 12
wlan: all os $(BUILD)/disk-wlan.img
	@$(if $(SDL_LIBS),,echo "make wlan needs SDL2 (pkg-config sdl2)"; exit 1)
	@$(BUILD)/strata-wlan -n $(if $(filter command line,$(origin N)),$(N),$(WN)) -c $(LAN_CORES) $(if $(NAT),-u) $(if $(WITH_RTL),-r) \
	  $(if $(FRESH),-f) $(if $(KEEP),-k) $(if $(WINDOWS),-w) $(if $(ZOOM),-z $(ZOOM))

# the swarm's demo (doc/swarm-proposal.md): make wlan with three machines and
# tools/swarm-demo.txt typed into them (a server registered with -s on beta,
# greet @beta, at beta ls / cat, on beta ps, on gamma cores); then the window
# is yours. make swarm-demo [NAT=1]
swarm-demo: all os $(BUILD)/disk-wlan.img
	@$(if $(SDL_LIBS),,echo "make swarm-demo needs SDL2 (pkg-config sdl2)"; exit 1)
	@$(BUILD)/strata-wlan -n 3 -c $(LAN_CORES) $(if $(NAT),-u) -T tools/swarm-demo.txt

lan: all os $(BUILD)/disk-lan.img
	@tools/lan.sh -n $(N) -c $(LAN_CORES) $(if $(NAT),-u) $(if $(WITH_RTL),-r) $(if $(WIN),-w) $(if $(FRESH),-f) $(if $(KEEP),-k)

boot-ws: $(BUILD)/strata-emu $(BUILD)/bootrom.stx $(BUILD)/disk-ws.img
	@cp $(BUILD)/disk-ws.img $(BUILD)/disk-run.img
	@$(BOOT_EMU) $(BOOT_NET) -d $(BUILD)/disk-run.img $(BUILD)/bootrom.stx

boot-wdoom: $(BUILD)/strata-emu $(BUILD)/bootrom.stx $(BUILD)/disk-wdoom.img
	@cp $(BUILD)/disk-wdoom.img $(BUILD)/disk-run.img
	@$(BOOT_EMU) $(BOOT_NET) -d $(BUILD)/disk-run.img $(BUILD)/bootrom.stx

# test-kira: Princess Kira's demos (their last frames' checksums), the pointer, sound and q (part of make test)
.PHONY: test-kira
test-kira: $(BUILD)/strata-emu os
	BUILD=$(BUILD) ./tools/test-kira.sh $(BUILD)/bootrom.stx $(BUILD)/disk.img

# test-sushi: SushiBelt's demos (their last frames' checksums), the pointer, sound and q (part of make test)
.PHONY: test-sushi
test-sushi: $(BUILD)/strata-emu os
	BUILD=$(BUILD) ./tools/test-sushi.sh $(BUILD)/bootrom.stx $(BUILD)/disk.img

# test-wdoom: the game's demo (its last frame's checksum), its sound and q (part of make test)
.PHONY: test-wdoom
test-wdoom: $(BUILD)/strata-emu os
	BUILD=$(BUILD) ./tools/test-wdoom.sh $(BUILD)/bootrom.stx $(BUILD)/disk.img

boot-demo: $(BUILD)/strata-emu os
	@cp $(BUILD)/disk.img $(BUILD)/disk-run.img
	@$(BUILD)/strata-emu -c 12 -g none -d $(BUILD)/disk-run.img -i os/demo.txt $(BUILD)/bootrom.stx

boot-rtl: $(BUILD)/strata-rtl os
	@cp $(BUILD)/disk.img $(BUILD)/disk-run.img
	@$(BUILD)/strata-rtl $(BOOT_NET) -d $(BUILD)/disk-run.img $(BUILD)/bootrom.stx

boot-rtl-demo: $(BUILD)/strata-rtl os
	@cp $(BUILD)/disk.img $(BUILD)/disk-run.img
	@$(BUILD)/strata-rtl -g none -d $(BUILD)/disk-run.img -i os/demo.txt $(BUILD)/bootrom.stx

# ---- FPGA block-RAM images (Arty A7: 2 cores, 128 KiB disk) -------------------
FPGA := fpga/build/images

$(BUILD)/mkhex: tools/mkhex.c common/stx.h common/platform.h asm/isa.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tools/mkhex.c

fpga-images: $(BUILD)/mkhex $(BUILD)/bootrom.stx $(BUILD)/kernel.stx $(BUILD)/mkdisk $(BUILD)/prog/hello $(BUILD)/prog/mandel
	@mkdir -p $(FPGA)
	$(BUILD)/mkdisk -b 256 -B "" -o $(FPGA)/disk.img -k $(BUILD)/kernel.stx
	$(BUILD)/mkhex ils $(BUILD)/bootrom.stx $(FPGA)/bootrom_ils.hex
	$(BUILD)/mkhex dls $(BUILD)/bootrom.stx $(FPGA)/bootrom_dls.hex
	$(BUILD)/mkhex disk $(FPGA)/disk.img 16384 $(FPGA)/disk.hex
	$(BUILD)/mkhex plat 2 256 $(FPGA)/plat.hex 16 65536

# ---- Strata Forth (lang/forth): make forth, forth-rtl, test-forth ------------
.PHONY: forth forth-rtl test-forth
FORTH_EMBED = awk '{gsub(/\\/,"\\\\"); gsub(/"/,"\\\""); printf "        .ascii \"%s\\n\"\n", $$0}'
FORTH_SRC := lang/forth/forth.s $(wildcard lang/forth/bare/*.s)
FORTH_FS  := lang/forth/core.fs lang/forth/tools.fs lang/forth/see.fs lang/forth/bare/start.fs
FORTH_OS_SRC := lang/forth/forth.s $(wildcard lang/forth/os/*.s)
FORTH_OS_FS  := lang/forth/core.fs lang/forth/os/os.fs

# the Forth source is embedded in the image's far section as .ascii lines:
# bare metal gets everything; the StrataOS program loads the tools from disk
$(BUILD)/forth/corefs.s: $(FORTH_FS)
	@mkdir -p $(BUILD)/forth
	$(FORTH_EMBED) $(FORTH_FS) > $@

$(BUILD)/forth.stx: $(FORTH_SRC) $(BUILD)/forth/corefs.s $(BUILD)/sasm
	$(BUILD)/sasm -I lang/forth/bare -I $(BUILD)/forth -g $(BUILD)/forth.map -o $@ lang/forth/forth.s

# the StrataOS program (lang/forth/os/: the platform layer on messages)
$(BUILD)/forth-os/corefs.s: $(FORTH_OS_FS)
	@mkdir -p $(BUILD)/forth-os
	$(FORTH_EMBED) $(FORTH_OS_FS) > $@

$(BUILD)/prog/forth: $(FORTH_OS_SRC) $(BUILD)/forth-os/corefs.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/prog
	$(BUILD)/sasm -T 0x8000 -r -n -I lang/forth/os -I $(BUILD)/forth-os -g $@.map -o $@ lang/forth/forth.s

# the C compiler's tests (lang/cc/tests/README.md):
#   test-cc       the whole ladder of C test programs, compiled and run inside StrataOS
#   test-cc-fast  a few tests of every rung, and the two example programs (part of make test)
#   test-cc-boot  the bootstrap: cc0 compiles cc.c, which reproduces itself (part of make test)
#   test-cc0      the whole ladder with the bootstrap compiler
#   test-cc-host  the whole ladder compiled by build/strata-cc, only run inside StrataOS
CC_TEST_DEPS := $(BUILD)/strata-emu $(BUILD)/mkdisk $(BUILD)/bootrom.stx $(BUILD)/kernel.stx $(SPROGS) $(BUILD)/prog/sh $(BUILD)/prog/rm \
                $(BUILD)/prog/cc $(BUILD)/prog/cc.u $(BUILD)/cc/cc.lib
.PHONY: test-cc test-cc-fast test-cc-boot test-cc0 test-cc-host
test-cc: $(CC_TEST_DEPS)
	BUILD=$(BUILD) lang/cc/tests/run.sh
test-cc0: $(CC_TEST_DEPS) $(BUILD)/prog/cc0
	BUILD=$(BUILD) CC_NAME=cc0 lang/cc/tests/run.sh
test-cc-host: $(CC_TEST_DEPS) $(BUILD)/strata-cc
	BUILD=$(BUILD) CC_HOST=$(BUILD)/strata-cc lang/cc/tests/run.sh
test-cc-fast: $(CC_TEST_DEPS) $(BUILD)/disk.img
	BUILD=$(BUILD) lang/cc/tests/run.sh -f lang/cc/tests/ladder/FAST.txt
	BUILD=$(BUILD) ./tools/test-cc.sh $(BUILD)/bootrom.stx $(BUILD)/disk.img
test-cc-boot: $(CC_TEST_DEPS) $(BUILD)/disk.img
	BUILD=$(BUILD) ./tools/test-cc-boot.sh $(BUILD)/bootrom.stx $(BUILD)/disk.img

# the disk of tools/test-http.sh: the standard one plus two requests as a
# browser sends them (CR LF; a 3 KB Cookie header), which the console cannot type
define HTTPDISK_CMD
@mkdir -p $(BUILD)/http-test
printf 'GET /www/style.css HTTP/1.1\r\nHost: localhost:8080\r\nUser-Agent: Mozilla/5.0 (test)\r\nAccept: text/css,*/*;q=0.1\r\nAccept-Language: en\r\nConnection: keep-alive\r\n\r\n' >$(BUILD)/http-test/browser.req
{ printf 'GET /doc/about?x=1 HTTP/1.1\r\nHost: localhost:8080\r\nCookie: '; for i in $$(seq 1 80); do printf 'c%s=0123456789abcdef0123456789abcdef; ' $$i; done; \
  printf '\r\nAccept: */*\r\n\r\n'; } >$(BUILD)/http-test/cookie.req
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_ARGS) -t test $(BUILD)/http-test/browser.req $(BUILD)/http-test/cookie.req
endef
$(BUILD)/http-test/disk.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) $(call recipe-stamp,HTTPDISK_CMD)
	$(HTTPDISK_CMD)

# the disk of tools/test-isolate.sh: the standard one plus dlsgap (tools/dlsgap.s),
# which checks that no process sees what another left in its core's D-LS or
# its arena, lsprot (tools/lsprot.s), which checks that user mode cannot reach
# the kernel's part of the Local Stores, and dlsgapcut, dlsgap without its last
# 8 bytes: its last section ends beyond the bytes loaded, and CREATE must refuse it
$(BUILD)/isol-test/%: tools/%.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/isol-test
	$(BUILD)/sasm -T 0x8000 -r -n -o $@ $<
# programs as sasm assembles a StrataOS program by default: paged code (units
# paged from the image through c15) and far data (a data cache, tgeom.FA); sh
# with -n (its data leaves no room for the cache). tools/test-paged.sh runs the
# vi and shell tests on a disk that has these in place of the usual ones.
PAGED_NAMES := vi sh cat wc grep seq ls
PAGED_PROGS := $(addprefix $(BUILD)/paged-test/,$(PAGED_NAMES))
$(BUILD)/paged-test/vi: os/progs/vi.s os/lib/sys.s $(BUILD)/vi-syntax.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/paged-test
	$(BUILD)/sasm -T 0x8000 -I $(BUILD) -o $@ $<
$(BUILD)/paged-test/sh: os/progs/sh.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/paged-test
	$(BUILD)/sasm -T 0x8000 -n -o $@ $<
$(BUILD)/paged-test/%: os/progs/%.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/paged-test
	$(BUILD)/sasm -T 0x8000 -o $@ $<
PAGED_ARGS = $(foreach w,$(DISK_ARGS),$(if $(filter $(addprefix $(BUILD)/prog/,$(PAGED_NAMES)),$(w)),$(BUILD)/paged-test/$(notdir $(w)),$(w)))
define PAGEDDISK_CMD
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(PAGED_ARGS) -t guest $(GUESTIMG) $(FORTH_GUEST) $(GOS_GUEST)
endef
$(BUILD)/paged-test/disk.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) $(GUESTIMG) $(FORTH_GUEST) $(GOS_GUEST) $(PAGED_PROGS) $(call recipe-stamp,PAGEDDISK_CMD)
	$(PAGEDDISK_CMD)

# far loads and stores (tgeom.FA): tools/fardata.s, the dispatcher's dmiss service
$(BUILD)/far-test/%: tools/%.s os/lib/sys.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/far-test
	$(BUILD)/sasm -T 0x8000 -r -n -o $@ $<
define FARDISK_CMD
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_ARGS) -t bin $(BUILD)/far-test/fardata
endef
$(BUILD)/far-test/disk.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) $(BUILD)/far-test/fardata $(call recipe-stamp,FARDISK_CMD)
	$(FARDISK_CMD)
$(BUILD)/isol-test/dlsgapcut: $(BUILD)/isol-test/dlsgap
	head -c $$(( $$(wc -c <$<) - 8 )) $< >$@
define ISOLDISK_CMD
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_ARGS) -t bin $(BUILD)/isol-test/dlsgap $(BUILD)/isol-test/lsprot $(BUILD)/isol-test/dlsgapcut
endef
$(BUILD)/isol-test/disk.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) $(BUILD)/isol-test/dlsgap $(BUILD)/isol-test/lsprot $(BUILD)/isol-test/dlsgapcut $(call recipe-stamp,ISOLDISK_CMD)
	$(ISOLDISK_CMD)

# the disk of tools/test-files.sh: the standard one plus 300 small files tagged
# many (f000 .. f299, each holding its own name): more files than one window
# of the file server's directory, or one DIR message, holds
MANY := $(shell i=0; while [ $$i -lt 300 ]; do printf '$(BUILD)/files-test/many/f%03d ' $$i; i=$$((i + 1)); done)
define FILESDISK_CMD
@mkdir -p $(BUILD)/files-test/many
@for f in $(MANY); do basename $$f > $$f; done
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_ARGS) -t many $(MANY) 2>&1 | cut -c1-200
endef
$(BUILD)/files-test/disk.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) $(call recipe-stamp,FILESDISK_CMD)
	$(FILESDISK_CMD)

# make bench-store: what the file system and the store cost (tools/bench-store.sh,
# doc/fs-split.md): an emulator that counts messages, and a disk with the
# files of test-files, dbbench and a script that writes 100 small files
.PHONY: bench-store
$(BUILD)/strata-emu-stats: emu/emu.c $(JIT_SRC) emu/jit/jit.h emu/jit/jit_be.h asm/isa.h common/stx.h common/platform.h common/display.h common/sound.h common/net.h common/netnat.h
	$(CC) $(CFLAGS) -DSTRATA_MSGSTATS $(SDL_CFLAGS) -o $@ emu/emu.c $(JIT_SRC) $(SDL_LIBS)
# an emulator that counts what context switches move, and what they would
# move with dirty-segment tracking (doc/ls-switch.md, tools/ls-stats.sh)
$(BUILD)/strata-emu-ls: emu/emu.c $(JIT_SRC) emu/jit/jit.h emu/jit/jit_be.h asm/isa.h common/stx.h common/platform.h common/display.h common/sound.h common/net.h common/netnat.h
	$(CC) $(CFLAGS) -DSTRATA_LSSTATS $(SDL_CFLAGS) -o $@ emu/emu.c $(JIT_SRC) $(SDL_LIBS)
.PHONY: ls-stats
ls-stats: $(BUILD)/strata-emu-ls $(BUILD)/bootrom.stx $(BUILD)/disk.img
	tools/ls-stats.sh $(BUILD)/strata-emu-ls $(BUILD) $(BUILD)/disk.img
$(BUILD)/bench/dbbench: tools/bench/dbbench.s os/lib/sys.s os/lib/kv.s $(BUILD)/sasm
	@mkdir -p $(BUILD)/bench
	$(BUILD)/sasm -T 0x8000 -r -n -o $@ $<
define BENCHDISK_CMD
@i=0; while [ $$i -lt 100 ]; do echo "echo $$i > /sm/f$$i"; i=$$((i + 1)); done > $(BUILD)/bench/small
@$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_ARGS) -t many $(MANY) -t bin $(BUILD)/bench/dbbench \
  -t bench $(BUILD)/bench/small 2>&1 | cut -c1-200
endef
$(BUILD)/bench/disk.img: $(BUILD)/files-test/disk.img $(BUILD)/bench/dbbench $(call recipe-stamp,BENCHDISK_CMD)
	$(BENCHDISK_CMD)
bench-store: $(BUILD)/strata-emu-stats $(BUILD)/bootrom.stx $(BUILD)/bench/disk.img
	tools/bench-store.sh $(BUILD)/strata-emu-stats $(BUILD) $(BUILD)/bench/disk.img

# the disk of `make test-forth`: the standard one plus the test files
define FORTHDISK_CMD
@mkdir -p $(BUILD)/forth-test
$(BUILD)/mkdisk -o $@ -k $(BUILD)/kernel.stx $(DISK_ARGS) -t forth $(wildcard lang/forth/tests/*.fs) \
  -t httptest $(wildcard lang/forth/tests/http/*)
endef
$(BUILD)/forth-test/disk.img: $(BUILD)/kernel.stx $(BUILD)/mkdisk $(DISK_FILES) $(wildcard lang/forth/tests/*.fs) \
                              $(wildcard lang/forth/tests/http/*) $(call recipe-stamp,FORTHDISK_CMD)
	$(FORTHDISK_CMD)

forth: $(BUILD)/strata-emu $(BUILD)/forth.stx
	@$(EMU) $(BUILD)/forth.stx

forth-rtl: $(BUILD)/strata-rtl $(BUILD)/forth.stx
	@$(BUILD)/strata-rtl $(BUILD)/forth.stx

# the demos: `make forth-demo-NAME` (NAME = tiers, multicore, gfx) runs
# lang/forth/demos/NAME.fs on the emulator; gfx keeps its window open (-H)
# until you close it. `make forth-demos` runs all three. The screen is
# FORTH_RES (default 640x400: Forth renders the 1280x800 default in ~20 s).
FORTH_RES ?= 640x400
FORTH_DEMOS := $(basename $(notdir $(wildcard lang/forth/demos/*.fs)))
.PHONY: forth-demos
forth-demo-%: $(BUILD)/strata-emu $(BUILD)/forth.stx lang/forth/demos/%.fs
	@$(EMU) -H -r $(FORTH_RES) -i lang/forth/demos/$*.fs $(BUILD)/forth.stx

forth-demos: $(BUILD)/strata-emu $(BUILD)/forth.stx
	@for d in $(FORTH_DEMOS); do \
	  printf '\n==== forth demo: %s ====\n' $$d; \
	  $(EMU) -H -r $(FORTH_RES) -i lang/forth/demos/$$d.fs $(BUILD)/forth.stx; \
	done

# test-forth: tests/test.fs bare metal on the emulator and the RTL, then as a
# StrataOS program (`forth -n 6`), and a preemption test (see tests/run-os.sh)
test-forth: $(BUILD)/strata-emu $(BUILD)/strata-rtl $(BUILD)/forth.stx $(BUILD)/bootrom.stx $(BUILD)/forth-test/disk.img
	BUILD=$(BUILD) NCORES=$(NCORES) lang/forth/tests/run.sh
	BUILD=$(BUILD) lang/forth/tests/run-os.sh

# ---- the conformance suite (conformance/): make conformance, make fuzz --------
# conformance  every conformance/tests/*.s on the interpreter, the JIT and the
#              RTL: self-checks and identical signatures (conformance/run.sh)
# fuzz         random programs on all three, compared (SEEDS=N, FIRST=seed)
.PHONY: conformance fuzz
SEEDS ?= 50
FIRST ?= 1
conformance: all
	BUILD=$(BUILD) NCORES=$(NCORES) ./conformance/run.sh

fuzz: all
	BUILD=$(BUILD) NCORES=$(NCORES) python3 conformance/fuzz/fuzz.py -n $(SEEDS) -s $(FIRST)

# ---- formal verification (formal/): make formal, make formal-NAME --------------
# SymbiYosys proofs of the RTL, one formal/NAME.sby per target (formal/README.md
# says what each proves and assumes). Not part of `make test`: some are slow.
# The RTL is converted with sv2v as for synthesis, with FORMAL defined, which
# brings in the property files (formal/props/) and the specifications
# (formal/spec/).
FORMAL_TARGETS := $(patsubst formal/%.sby,%,$(wildcard formal/*.sby))
.PHONY: formal formal-report $(addprefix formal-,$(FORMAL_TARGETS))
formal/build/strata.v: $(RTL) $(wildcard formal/spec/*.sv formal/props/*.svh)
	@mkdir -p formal/build
	sv2v -DFORMAL -Iformal/props -E assert $(RTL) $(wildcard formal/spec/*.sv) > $@
$(addprefix formal-,$(FORMAL_TARGETS)): formal-%: formal/build/strata.v
	sby -f --prefix formal/build/$* formal/$*.sby
formal: formal/build/strata.v
	./formal/run.sh
formal-report:
	./formal/run.sh -r

# ---- the JIT (emu/jit/): make test-jit, make bench ----------------------------
.PHONY: test-jit bench
test-jit: $(BUILD)/strata-emu examples $(BUILD)/forth.stx
	BUILD=$(BUILD) NCORES=$(NCORES) ./tools/test-jit.sh

bench: $(BUILD)/strata-emu examples $(BUILD)/forth.stx
	BUILD=$(BUILD) NCORES=$(NCORES) ./tools/bench-jit.sh

# ---- the emulator in the browser (web/web.c, site/play/) ----------------------
# web-assets  the images the play page runs (sasm and cc only, no Verilator)
# wasm        build/web/: strata-emu.js + .wasm (Emscripten; the JIT is
#             emu/jit/jit_wasm.c), images/ and the Forth demos/
# web-code    build/web-code/: the sources and manifest.json of the source
#             browser (site/code/), by tools/web-code.py
# web-docs    build/web-docs/: the manual on the web, isa/ (every instruction)
#             and arch/ (the architecture outline), by doc/manual/gen/genweb.py
#             from the manual's sources (the same data as make manual); and
#             forth/ (every Forth word with its source, and a playground that
#             runs the play page's worker), by doc/manual/gen/genforth.py
#             from lang/forth/; and os/ (site/os/ with the servers' message
#             tables made from their sources, by tools/web-os.py)
# web-site    build/web-site/: site/ with build/web/ under play/ and
#             build/web-code/ under code/; preview it with
#             python3 -m http.server --directory build/web-site
# test-wasm   the WebAssembly build under node against the native interpreter:
#             interpreted and with the WebAssembly JIT (tools/test-wasm.sh)
EMCC ?= emcc
WEB := $(BUILD)/web
WEB_IMAGES := $(BUILD)/bootrom.stx $(BUILD)/disk.img $(BUILD)/disk-ws.img $(BUILD)/disk-wdoom.img $(BUILD)/forth.stx \
              $(BUILD)/disk-lan.img $(BUILD)/disk-wlan.img \
              $(BUILD)/examples/gfx.stx $(BUILD)/examples/hello.stx $(BUILD)/examples/mandel.stx \
              $(BUILD)/ws/wsdemo.stx
.PHONY: web-assets wasm web-code web-site test-wasm
web-assets: $(WEB_IMAGES)

build-wasm: $(WEB)/strata-emu.js
build-wasm-test: $(WEB)/strata-emu.js $(BUILD)/strata-emu $(BUILD)/sasm examples $(BUILD)/forth.stx $(BUILD)/ws/wsdemo.stx $(BUILD)/netrelay os $(BUILD)/disk-lan.img
test-wasm: build-wasm-test
	BUILD=$(BUILD) NCORES=$(NCORES) ./tools/test-wasm.sh

# one build for the page's worker and for node (tools/wasm-run.js, the tests)
# (emu/jit/jit_wasm.c is the JIT: it generates WebAssembly at run time and
# installs it in the module's function table, hence ALLOW_TABLE_GROWTH)
$(WEB)/strata-emu.js: web/web.c emu/emu.c $(DBG_ENGINE) emu/jit/jit_wasm.c emu/jit/jit.h emu/jit/jit_be.h asm/isa.h common/stx.h common/platform.h common/display.h common/sound.h common/net.h common/netnat.h
	@mkdir -p $(WEB)
	$(CACHED) "emu.js $$($(EMCC) --version | head -1)" -o $@ -o $(@:.js=.wasm) -i web -i emu -i common -i asm/isa.h -i Makefile -- \
	$(EMCC) -std=gnu11 -O3 -Wall -DNO_SDL -o $@ web/web.c emu/jit/jit_wasm.c \
	  -sMODULARIZE=1 -sEXPORT_NAME=createStrata -sENVIRONMENT=worker,node -sINVOKE_RUN=0 -sEXIT_RUNTIME=0 \
	  -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=128MB -sALLOW_TABLE_GROWTH=1 \
	  -sEXPORTED_FUNCTIONS=_main,_web_run,_web_paint,_web_input,_web_break,_web_pointer,_web_pointer_used,_web_audio,_web_audio_rate,_web_stop,_web_finish,_web_stat,_jit_wasm_stat,_jit_wasm_set_hot,_jit_wasm_set_budget,_web_dbg,_web_dbg_run,_web_dbg_events,_web_dbg_repaint,_malloc,_free \
	  -sEXPORTED_RUNTIME_METHODS=callMain,FS,HEAPU8,wasmMemory,wasmTable,UTF8ToString,stringToNewUTF8

# wasm-rtl: the RTL simulator for the browser: build/web/strata-rtl.js + .wasm.
# Verilator turns the SystemVerilog into C++ (no host compile), em++ builds
# it with web/web_rtl.cpp, which drives sim/main.cpp's harness through the
# same calls as the emulator's module, so the play page's worker can run
# either ("Machine: RTL simulator"). WEB_RTL_CORES cores (the RTL's NCORES is
# fixed when it is built). Needs verilator and em++; the site works without
# it (the page hides the choice when strata-rtl.wasm is not there).
EMXX ?= em++
WEB_RTL_CORES ?= 8
VERILATOR_ROOT ?= $(shell verilator --getenv VERILATOR_ROOT 2>/dev/null)
.PHONY: wasm-rtl test-wasm-rtl
wasm-rtl: $(WEB)/strata-rtl.js
# test-wasm-rtl: that build under node against the native simulator
# (tools/test-wasm-rtl.sh): same output, same cycle counts, same frame
build-wasm-rtl-test: $(WEB)/strata-rtl.js $(BUILD)/strata-rtl examples
test-wasm-rtl: build-wasm-rtl-test
	BUILD=$(BUILD) ./tools/test-wasm-rtl.sh
$(WEB)/strata-rtl.js: $(RTL) sim/main.cpp web/web_rtl.cpp web/web_rtl_stubs.c common/stx.h common/platform.h common/display.h common/net.h common/netnat.h asm/isa.h
	@mkdir -p $(WEB) $(BUILD)/web-rtl
	$(CACHED) "rtl.js $$(verilator --version) $$($(EMXX) --version | head -1) $(WEB_RTL_CORES) $(NXMAP) $(DLS_KIB) $(ILS_KIB) $(STREAM) $(LS_1P)" \
	  -o $@ -o $(@:.js=.wasm) -i rtl -i sim -i web -i common -i asm/isa.h -i Makefile -- sh -c '\
	verilator --cc -O3 --x-assign fast --x-initial fast \
	  -Wall -Wno-UNUSEDSIGNAL -Wno-UNUSEDPARAM \
	  -DSIMULATION -GNCORES=$(WEB_RTL_CORES) -GNXMAP=$(NXMAP) -GDLS_KIB=$(DLS_KIB) -GILS_KIB=$(ILS_KIB) $(VBITS) --top-module strata_top \
	  -Mdir $(BUILD)/web-rtl/obj $(RTL) && \
	$(EMCC) -O2 -c -o $(BUILD)/web-rtl/stubs.o web/web_rtl_stubs.c && \
	$(EMXX) -std=c++17 -O2 -include cstdint -DNO_SDL -DVL_IGNORE_UNKNOWN_ARCH -DNCORES=$(WEB_RTL_CORES) -DNXMAP=$(NXMAP) -DDLS_KIB=$(DLS_KIB) -DILS_KIB=$(ILS_KIB) \
	  -I$(BUILD)/web-rtl/obj -I$(VERILATOR_ROOT)/include -I$(VERILATOR_ROOT)/include/vltstd \
	  -o $@ web/web_rtl.cpp $(BUILD)/web-rtl/stubs.o $(BUILD)/web-rtl/obj/Vstrata_top*.cpp \
	  $(VERILATOR_ROOT)/include/verilated.cpp $(VERILATOR_ROOT)/include/verilated_dpi.cpp $(VERILATOR_ROOT)/include/verilated_threads.cpp \
	  -sMODULARIZE=1 -sEXPORT_NAME=createStrataRtl -sENVIRONMENT=worker,node -sINVOKE_RUN=0 -sEXIT_RUNTIME=0 \
	  -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=256MB -sSTACK_SIZE=1MB \
	  -sEXPORTED_FUNCTIONS=_main,_web_run,_web_paint,_web_input,_web_break,_web_pointer,_web_pointer_used,_web_stop,_web_finish,_web_stat,_malloc,_free \
	  -sEXPORTED_RUNTIME_METHODS=callMain,FS,HEAPU8'

# the web debugger's examples (site/debug/): images, their maps (sasm -g) and
# the sources the maps name, under build/web/debug/ (the site's play/debug/)
DEBUG_EXAMPLES := hello pipeline clock stream_sum parsum overlay swcache race
DEBUG_ASSETS := $(foreach e,$(DEBUG_EXAMPLES),$(BUILD)/examples/$(e).stx $(BUILD)/examples/$(e).map)

# (a map is written with its image; this rebuilds an image made before maps were)
# (after the image's own rule, never beside it: both write both files)
$(BUILD)/examples/%.map: $(BUILD)/examples/%.stx
	@test -f $@ || $(BUILD)/sasm -g $@ -o $< examples/$*.s
	@touch $@

wasm: $(WEB)/strata-emu.js web-assets $(DEBUG_ASSETS) $(BUILD)/msgops.txt
	@mkdir -p $(WEB)/images $(WEB)/demos $(WEB)/debug/src/examples/lib
	cp $(WEB_IMAGES) $(WEB)/images/
	cp lang/forth/demos/*.fs $(WEB)/demos/
	ls lang/forth/demos | sed -n 's/\.fs$$//p' > $(WEB)/demos/index.txt
	@mkdir -p $(WEB)/stralog
	cp lang/stralog/examples/*.pl $(WEB)/stralog/
	ls lang/stralog/examples | sed -n 's/\.pl$$//p' > $(WEB)/stralog/index.txt
	cp $(DEBUG_ASSETS) $(WEB)/debug/
	cp $(patsubst %,examples/%.s,$(DEBUG_EXAMPLES)) $(WEB)/debug/src/examples/
	cp examples/lib/*.s $(WEB)/debug/src/examples/lib/
	echo $(DEBUG_EXAMPLES) | tr ' ' '\n' > $(WEB)/debug/index.txt
	@mkdir -p $(WEB)/debug/os/prog
	cp $(BUILD)/bootrom.map $(BUILD)/kernel.map $(BUILD)/msgops.txt $(WEB)/debug/os/
	cp $(BUILD)/prog/*.map $(WEB)/debug/os/prog/
	ls $(BUILD)/prog | sed -n 's/\.map$$//p' > $(WEB)/debug/os/prog.txt

web-code:
	rm -rf $(BUILD)/web-code
	mkdir -p $(BUILD)/web-code
	python3 tools/web-code.py $(BUILD)/web-code

.PHONY: web-docs
web-docs:
	rm -rf $(BUILD)/web-docs
	mkdir -p $(BUILD)/web-docs
	python3 doc/manual/gen/genweb.py $(BUILD)/web-docs
	python3 tools/web-os.py $(BUILD)/web-docs

web-site: wasm web-code web-docs
	rm -rf $(BUILD)/web-site
	mkdir -p $(BUILD)/web-site
	cp -r site/. $(BUILD)/web-site/
	cp -r $(WEB)/. $(BUILD)/web-site/play/
	cp -r $(BUILD)/web-code/. $(BUILD)/web-site/code/
	cp -r $(BUILD)/web-docs/. $(BUILD)/web-site/
	tools/web-stamp.sh $(BUILD)/web-site $$(git rev-parse --short HEAD 2>/dev/null || date +%s)

# ---- the window server's renderers (os/ws/, os/lib/gfx.s): bare-metal demo -
# ws-demo   the demo in a window: splash, four tiles, palette (Alt+Space),
#           Alt+1..4 focus, Alt+Enter terminal, Alt+Q close, Alt+Shift+Q quit
# ws-shots  build/ws-shots/*.png: frames NAME:N of the scripted run
# ws-perf   instruction counts: full frame, terminal line, lattice pulse
# The demo is one file with two knobs (SHOT, PERF) set by a wrapper here.
.PHONY: ws-demo ws-shots ws-perf ws-check
WS_SRC   := $(wildcard os/ws/*.s) os/lib/gfx.s os/lib/font/font.s examples/lib/print.s
WS_SHOTS := splash:50 slide:249 desktop:450 focus:470 palette:525
WS_ASM    = printf 'SHOT = %s\nPERF = %s\n        .include "%s"\n' $(1) $(2) "$(CURDIR)/os/ws/wsdemo.s" > $(3).s && \
            $(BUILD)/sasm -I os/ws -I os/lib -o $(3).stx $(3).s

$(BUILD)/ws/wsdemo.stx: $(WS_SRC) $(BUILD)/sasm
	@mkdir -p $(BUILD)/ws
	@$(call WS_ASM,0,0,$(BUILD)/ws/wsdemo)

ws-demo: $(BUILD)/strata-emu $(BUILD)/ws/wsdemo.stx
	@$(BUILD)/strata-emu -c 1 -H $(BUILD)/ws/wsdemo.stx

ws-shots: $(BUILD)/strata-emu $(BUILD)/sasm $(WS_SRC)
	@mkdir -p $(BUILD)/ws-shots
	@for s in $(WS_SHOTS); do n=$${s%%:*}; f=$${s##*:}; \
	  $(call WS_ASM,$$f,0,$(BUILD)/ws-shots/$$n) && \
	  $(BUILD)/strata-emu -c 1 -g none -F $(BUILD)/ws-shots/$$n.ppm $(BUILD)/ws-shots/$$n.stx 2>/dev/null && \
	  { sips -s format png $(BUILD)/ws-shots/$$n.ppm --out $(BUILD)/ws-shots/$$n.png >/dev/null 2>&1 || true; } && \
	  echo "build/ws-shots/$$n (frame $$f)"; done

# ws-check: at each shot frame, the damage-driven picture equals a full redraw
ws-check: $(BUILD)/strata-emu $(BUILD)/sasm $(WS_SRC)
	@mkdir -p $(BUILD)/ws
	@for s in $(WS_SHOTS); do f=$${s##*:}; \
	  $(call WS_ASM,$$f,0,$(BUILD)/ws/chk-a) && $(call WS_ASM,$$f,2,$(BUILD)/ws/chk-b) && \
	  $(BUILD)/strata-emu -c 1 -g none -F $(BUILD)/ws/chk-a.ppm $(BUILD)/ws/chk-a.stx 2>/dev/null && \
	  $(BUILD)/strata-emu -c 1 -g none -F $(BUILD)/ws/chk-b.ppm $(BUILD)/ws/chk-b.stx 2>/dev/null && \
	  if cmp -s $(BUILD)/ws/chk-a.ppm $(BUILD)/ws/chk-b.ppm; then echo "frame $$f: ok"; \
	  else echo "frame $$f: DIFFERS"; exit 1; fi; done

ws-perf: $(BUILD)/strata-emu $(BUILD)/sasm $(WS_SRC)
	@mkdir -p $(BUILD)/ws
	@$(call WS_ASM,450,1,$(BUILD)/ws/perf)
	@$(BUILD)/strata-emu -c 1 -g none $(BUILD)/ws/perf.stx 2>/dev/null

# ---- the Architecture Reference Manual (needs tectonic: brew install tectonic)
manual:
	cd doc/manual && python3 gen/geninsns.py && tectonic main.tex
	cp doc/manual/main.pdf doc/Strata-Architecture-Reference-Manual.pdf

clean:
	rm -rf $(BUILD)

# The store on the host (doc/strata-fs-proposal.md): its tests against a
# model and against power cuts.

$(BUILD)/stdb-test: tools/stdb/store.c tools/stdb/test.c tools/stdb/stdb.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ tools/stdb/store.c tools/stdb/test.c

# the tool that checks and reads a disk image
$(BUILD)/stdb: $(STDB_LIB) $(STDB_HDR) tools/stdb/stdb.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(STDB_LIB) tools/stdb/stdb.c

$(BUILD)/stdb-many: $(STDB_LIB) $(STDB_HDR) tools/stdb/many.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(STDB_LIB) tools/stdb/many.c

# test-stdb: the store against a model and power cuts; then a million files
# (about ten seconds, 1.5 GiB of memory), and 20,000 on small pages (trees
# four levels high)
.PHONY: test-stdb
test-stdb: $(BUILD)/stdb-test $(BUILD)/stdb-many
	$(BUILD)/stdb-test
	$(BUILD)/stdb-many 1000000
	$(BUILD)/stdb-many 20000 1024
