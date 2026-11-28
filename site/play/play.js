// The play page: runs strata-emu (web/web.c, built with `make wasm`) in the
// browser. The emulator lives in a Web Worker (worker.js), where it runs
// continuously; this file only moves bytes: console output to the
// terminal, keys to the worker, framebuffer rows to the canvas. Each run is
// a fresh worker with a fresh instance of the WebAssembly module (Reset =
// a new worker), given the images fetched from images/ and the desktop
// flags. The page compiles the module once and hands it to every worker.
"use strict";

// The build id (tools/web-stamp.sh puts the commit here): every asset URL
// carries it, so a browser never mixes files of two deploys.
const BUILD = "__BUILD__";

// The JIT's default per device, its limits on iPhone and iPad and the
// fallback after a page lost to it: jit.js (StrataJIT), shared with the
// Forth playground.
const JIT_LIMITS = StrataJIT.LIMITS;
const V = "?v=" + BUILD;

const PRESETS = {
  os: {
    files: ["bootrom.stx", "disk.img"],
    args: ["-c", "12", "-d", "disk.img", "bootrom.stx"],
    fitScreen: true,
    sound: true,
    about: "StrataOS on 12 cores: the boot ROM loads the kernel into every core's Local Stores, then the servers and the shell start.",
    tries: ["help", "ls /", "ps", "cores", "-n 3 mandel", "ws"],
    keys: [["ws", "the window server (click the screen first)"], ["Alt+P", "launch a program, wdoom among them"], ["Alt+Enter", "a new terminal"], ["Alt+F", "the window full screen"], ["Alt+?", "every key"]],
    net: true,
  },
  osws: {
    files: ["bootrom.stx", "disk-ws.img"],
    args: ["-c", "12", "-d", "disk-ws.img", "bootrom.stx"],
    fitScreen: true,
    screenKeys: true,
    sound: true,
    about: "StrataOS with the window server started at boot: real ws, its terminals running the real shell.",
    keys: [["any key", "dismiss the help"], ["Alt+Enter", "a new terminal"], ["Alt+P", "launch a program (try wdoom)"], ["Alt+F", "the window full screen"], ["Alt+Z", "the only tile (again: back)"], ["click", "focus a tile"], ["wheel", "scroll a terminal back"], ["Alt+?", "the help again"]],
    net: true,
  },
  kira: {
    files: ["bootrom.stx", "disk.img"],
    args: ["-c", "12", "-d", "disk.img", "bootrom.stx"],
    fitScreen: true,
    screenKeys: true,
    sound: true,
    type: "ws kira\n",
    about: "Gentle games for a small child, in Strata assembly: no enemies, no timer, no way to lose. Click the screen, press a key.",
    keys: [["mouse", "does everything"], ["arrows", "walk Kira, or move the hand"], ["Space", "press with the hand; look through Kira's eyes"], ["1–4", "Friends, Garden, Paint, Music"], ["M", "back to the menu"]],
  },
  plat: {
    files: ["bootrom.stx", "disk.img"],
    args: ["-c", "12", "-d", "disk.img", "bootrom.stx"],
    fitScreen: true,
    screenKeys: true,
    sound: true,
    type: "ws plat\n",
    about: "A city-building game in Strata assembly: roads, rail, power, zones; the town grows when it has power, a road and demand. Click the screen, press a key.",
    keys: [["left button", "use the tool (drag for a line)"], ["right button, wheel", "move the map"], ["B R L T", "bulldozer, road, power line, rail"], ["1 2 3", "homes, shops & offices, industry"], ["4 5 6", "police, fire station, park"], ["P E", "coal, solar plant"], ["M G J H", "maps, budget, paper, history"], ["Z X", "zoom in, out"], ["[ ]", "tax rate"], ["0 - =", "pause, slower, faster"], ["V", "events: fire, flood, storm…"], ["S Y C O N", "save, past years, scenarios, gallery, new land"], ["Q", "quit"]],
  },
  sushi: {
    files: ["bootrom.stx", "disk.img"],
    args: ["-c", "12", "-d", "disk.img", "bootrom.stx"],
    fitScreen: true,
    screenKeys: true,
    sound: true,
    type: "ws sushi\n",
    about: "A conveyor-belt sushi bar in Strata assembly: give each customer's order to a cook before their patience runs out, and sweep the stale plates off the belt. Click the screen, press a key.",
    keys: [["Space", "how to play, then open the bar"], ["1 2 3", "give the chosen order to a cook"], ["arrows", "choose another order"], ["click", "a bubble, then a cook; a plate to sweep it off"], ["Z", "sweep the oldest stale plate off"], ["I", "how you earn, the cooks' cards"], ["click the bar", "the money or a cook's face: their card"], ["Q", "quit"]],
  },
  nav: {
    files: ["bootrom.stx", "disk.img"],
    args: ["-c", "12", "-d", "disk.img", "bootrom.stx"],
    fitScreen: true,
    type: "nav /src /bin\n",
    about: "Two-panel file navigator for StrataOS's tag file system, in the Norton/Midnight Commander tradition. Type anything to search the whole disk.",
    keys: [["arrows, Tab", "move, switch panel"], ["Enter, Backspace", "into a directory, up"], ["F3 F4", "view, edit in vi"], ["F5 F2 F8", "copy, tag, delete"], ["typing", "search as you type (sh, lang=asm)"], ["Ctrl-X", "a command line"], ["F10", "quit (Esc+digit = F-key)"]],
  },
  cc: {
    files: ["bootrom.stx", "disk.img"],
    args: ["-c", "12", "-d", "disk.img", "bootrom.stx"],
    fitScreen: true,
    sound: true,
    type: "cc /src/hi.c && hi\n",
    about: "The C compiler, running on the machine: the page compiles /src/hi.c and runs it.",
    tries: ["cat /src/hi.c", "cc -o calc /src/calc.c && calc", "cc /src/math.c && math", "ls /src/cc"],
    link: ["The C page", "../c/"],
    net: true,
  },
  stratalk: {
    files: ["bootrom.stx", "disk.img"],
    args: ["-c", "12", "-d", "disk.img", "bootrom.stx"],
    fitScreen: true,
    type: "stratalk -j\n",
    about: "A Smalltalk for Strata, its REPL with the JIT on. Tab completes; the arrows recall lines.",
    tries: ["3 + 4", "100 factorial", "(1 to: 10) collect: [:i | i * i]", "Proc ps", "(File named: '/stratalk/examples/queens.st') fileIn"],
    link: ["Every class and method", "../stratalk/"],
  },
  stralog: {
    files: ["bootrom.stx", "disk.img"],
    args: ["-c", "12", "-d", "disk.img", "bootrom.stx"],
    fitScreen: true,
    type: "-m 8 stralog\n",
    about: "A Prolog for Strata: every term lives in far memory, worked on through windows in the Local Store. After an answer, ; asks for the next.",
    tries: ["[queens].", "queens2(8, Qs), show(Qs).", "[family].", "ancestor(A, jim).", "statistics."],
    link: ["Every predicate, with examples", "../stralog/"],
  },
  wdoom: {
    files: ["bootrom.stx", "disk-wdoom.img"],
    args: ["-c", "12", "-d", "disk-wdoom.img", "bootrom.stx"],
    fitScreen: true,
    screenKeys: true,
    sound: true,
    about: "A first-person shooter in Strata assembly, a window server client, with Freedoom's art and sounds. Click the screen, press a key.",
    keys: [["W S, arrows", "walk and turn"], ["A D", "step sideways"], ["Space, click", "fire"], ["drag", "turn"], ["E", "open doors, the exit switch"], ["Q", "quit"]],
  },
  ws: {
    files: ["wsdemo.stx"],
    args: ["-c", "1", "wsdemo.stx"],
    fitScreen: true,
    screenKeys: true,
    about: "The window server's drawing code on bare metal, with a simulated OS behind it. Click the screen first.",
    keys: [["Alt+P", "the launch palette"], ["Alt+1..4, Alt+arrows", "focus"], ["Alt+Enter", "a new terminal"], ["Alt+Q", "close"]],
  },
  gfx: {
    files: ["gfx.stx"],
    args: ["-c", "8", "gfx.stx"],
    about: "Eight cores each own a band of the framebuffer through a capability and draw a Mandelbrot set into it.",
  },
  forth: {
    files: ["forth.stx"],
    args: ["-c", "8", "-r", "640x400", "forth.stx"],
    demos: true,
    about: "Strata Forth on bare metal: words compile to native code. Pick a demo, or type.",
    tries: ["7 dup * .", "words", "see dup"],
    link: ["Every word", "../forth/"],
  },
  hello: {
    files: ["hello.stx"],
    args: ["-c", "8", "hello.stx"],
    about: "Local Stores, output as a transfer, and a token passed down a chain of cores.",
  },
  mandel: {
    files: ["mandel.stx"],
    args: ["-c", "8", "mandel.stx"],
    about: "Each core renders a band of one text frame it owns exclusively; the bands are collected in order.",
  },
};

const $ = (id) => document.getElementById(id);
const statusEl = $("status"), aboutEl = $("about"), canvas = $("screen"), screenPanel = $("screen-panel");
const ctx = canvas.getContext("2d");
const enc = new TextEncoder();

// ---------------------------------------------------------------- terminal
const term = new Terminal({
  convertEol: true,
  cursorBlink: true,
  macOptionIsMeta: true,
  scrollback: 5000,
  fontFamily: '"JetBrains Mono", ui-monospace, Menlo, monospace',
  fontSize: 13.5,
  theme: {
    background: "#05080f", foreground: "#cfe8ff", cursor: "#ffb347", cursorAccent: "#05080f",
    selectionBackground: "rgba(77, 225, 255, 0.3)",
    black: "#0b1120", red: "#ff6b6b", green: "#5be3a1", yellow: "#ffb347", blue: "#4d8dff",
    magenta: "#c38bff", cyan: "#4de1ff", white: "#cfe8ff",
    brightBlack: "#5b7088", brightRed: "#ff8f8f", brightGreen: "#8af0bf", brightYellow: "#ffd08a",
    brightBlue: "#7fb0ff", brightMagenta: "#dab4ff", brightCyan: "#9bf0ff", brightWhite: "#ffffff",
  },
});
const fit = new FitAddon.FitAddon();
term.loadAddon(fit);
term.open($("term"));
// Rows fill exactly the visible box: fit now, again once the web font has
// loaded (its cell size differs from the fallback's; re-setting the font
// makes xterm measure it again), and whenever the box changes size.
function refit() {
  try { fit.fit(); } catch (e) { /* not laid out yet */ }
  term.scrollToBottom();
}
refit();
document.fonts.load('13.5px "JetBrains Mono"').then(() => document.fonts.ready).then(() => {
  const f = term.options.fontFamily;
  term.options.fontFamily = "monospace";
  term.options.fontFamily = f;
  refit();
});
new ResizeObserver(refit).observe($("term"));
addEventListener("resize", refit);
term.writeln("\x1b[36mStrata\x1b[0m emulator in WebAssembly. Pick something to run above.");

// ---------------------------------------------------------------- state
// Several machines can run at once, all of one preset, on one LAN (lan.js).
// Each has a record (machines[]): its worker, its console's history, its
// screen (an off-screen canvas), its status, its LAN membership. The terminal,
// the screen and the status line show the selected one; W, stopped and stat
// are the selected machine's.
let W = null;          // the selected machine's worker
let current = null;    // the preset key
let stopped = true;    // the selected machine has stopped (halted, deadlock, exit) or none is running
let stat = null;       // the selected machine's latest status message
let last = { t: 0, steps: 0 }, mips = 0, runStart = 0;
const machines = [];   // {idx, name, n, worker, stopped, hist, histLen, off, stat, last, mips, runStart, text, textStopped, typeAtPrompt, promptTail, member}
let sel = -1;          // the selected machine's index in machines
const NAMES = ["alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta", "theta"];
const HIST_MAX = 1 << 20; // console bytes kept per machine (shown again when it is selected)
const LAN_DISKS = { "disk.img": "disk-lan.img", "disk-ws.img": "disk-wlan.img" }; // on a LAN: net started at boot
const selected = () => (sel >= 0 ? machines[sel] : null);

// ?jit=0 starts with the JIT off, ?jit=1 on; the checkbox restarts the
// current preset. Otherwise the JIT starts on, except on iPhones and after
// the JIT has cost this browser the page (jit.js); then a note beside the
// checkbox says so, and ticking the box forgets it.
const params = new URLSearchParams(location.search);
const jitBox = $("jit");
const jitStart = StrataJIT.choose(params);
jitBox.checked = jitStart.on;
if (jitStart.note) {
  $("jitnote").textContent = jitStart.note + " Tick JIT to turn it back on.";
  $("jitnote").hidden = false;
}

// The machine: the emulator (strata-emu.wasm) or the RTL simulator
// (strata-rtl.wasm: the SystemVerilog itself, turned into C++ by Verilator
// and compiled to WebAssembly; `make wasm-rtl`). ?machine=rtl picks the RTL.
// It is some thousand times slower than the emulator's JIT (a few hundred
// thousand clock cycles a second for 8 cores), has no JIT, no network far end,
// and its timer counts clock cycles (-T virtual: a 100 MHz machine), so
// machine time runs far behind the wall clock. The choice is hidden when the
// site was built without it.
const machineSel = $("machine");
const RTL_CORES = 8; // WEB_RTL_CORES in the Makefile: the RTL's core count is fixed when it is built
if (params.get("machine") === "rtl") machineSel.value = "rtl";
fetch("strata-rtl.wasm" + V, { method: "HEAD" }).then((r) => {
  if (!r.ok) throw new Error("no RTL build");
}).catch(() => {
  machineSel.value = "emu";
  $("machine-wrap").hidden = true;
});
function machine() { return machineSel.value === "rtl" ? "rtl" : "emu"; }

const wasmModules = {};
async function compileWasm(which) {
  if (wasmModules[which]) return wasmModules[which];
  const file = (which === "rtl" ? "strata-rtl.wasm" : "strata-emu.wasm") + V;
  try {
    wasmModules[which] = await WebAssembly.compileStreaming(fetch(file));
  } catch (e) { // a server without application/wasm
    wasmModules[which] = await WebAssembly.compile(await (await fetch(file)).arrayBuffer());
  }
  return wasmModules[which];
}

// The emulator's flags for a preset, as strata-rtl takes them: no -c (the
// core count is the build's), and a small screen where the preset would
// draw a large one (every pixel costs clock cycles here).
function rtlArgs(p) {
  const out = [];
  for (let i = 0; i < p.args.length; i++) {
    if (p.args[i] === "-c") { i++; continue; }
    out.push(p.args[i]);
  }
  if (!out.includes("-r")) out.unshift("-r", "640x400");
  return ["-T", "virtual", ...out];
}

const files = new Map();
function fetchFile(name) {
  if (!files.has(name))
    files.set(name, fetch("images/" + name + V).then((r) => {
      if (!r.ok) throw new Error(`images/${name}: ${r.status}`);
      return r.arrayBuffer();
    }));
  return files.get(name);
}

// ---------------------------------------------------------------- input
// Bytes for the console, as the desktop keyboard sends them (spec 1.4).
// The worker queues them and feeds the guest as its input queue drains.
function sendText(s) {
  if (!W || stopped) return;
  let bytes = [];
  const flush = () => { if (bytes.length) { W.postMessage({ t: "input", data: new Uint8Array(bytes) }); bytes = []; } };
  for (const ch of s) {
    if (ch === "\x03") { flush(); W.postMessage({ t: "break" }); continue; } // Ctrl-C is the break key
    for (const b of enc.encode(ch === "\r" ? "\n" : ch)) bytes.push(b);        // Enter is LF
  }
  flush();
}
function sendBreak() { if (W && !stopped) W.postMessage({ t: "break" }); }

term.onData((d) => { term.scrollToBottom(); sendText(d); });

// Alt+key as the desktop window sends it (spec 1.4): the xterm modified-key
// forms, which cannot be typed by hand, so the window server tells Alt+P from
// Esc and then p by the bytes, not by time. A character is ESC [ 27 ; 3 ;
// code ~ (Enter: 13), an arrow, Home or End ESC [ 1 ; 3 X, Delete, Page Up
// or Down ESC [ n ; 3 ~.
function altSeq(s) {
  let m = /^\x1b\[([A-DHF])$/.exec(s);
  if (m) return "\x1b[1;3" + m[1];
  if ((m = /^\x1b\[(\d+)~$/.exec(s))) return `\x1b[${m[1]};3~`;
  if ([...s].length === 1) return `\x1b[27;3;${s === "\n" ? 13 : s.codePointAt(0)}~`;
  return s;
}
// The canvas keyboard: the same mapping as the desktop window.
const KEYS = {
  Enter: "\n", Backspace: "\x7f", Tab: "\t", Escape: "\x1b",
  ArrowUp: "\x1b[A", ArrowDown: "\x1b[B", ArrowRight: "\x1b[C", ArrowLeft: "\x1b[D",
  Home: "\x1b[H", End: "\x1b[F", Delete: "\x1b[3~", PageUp: "\x1b[5~", PageDown: "\x1b[6~",
};
function onScreenKey(e) {
  if (e.metaKey) return; // Cmd belongs to the host
  let s = KEYS[e.key];
  const letter = /^Key([A-Z])$/.exec(e.code);
  if (!s && e.ctrlKey && letter) s = String.fromCharCode(letter[1].charCodeAt(0) - 64); // Ctrl-C = 0x03 = break
  else if (!s && e.altKey && letter) s = e.shiftKey ? letter[1] : letter[1].toLowerCase();
  else if (!s && e.altKey && /^Digit\d$/.test(e.code) && !e.shiftKey) s = e.code[5];
  else if (!s && e.altKey && e.code === "Space") s = " "; // (Option+Space, Option+? are other characters on a Mac)
  else if (!s && e.altKey && e.code === "Slash") s = e.shiftKey ? "?" : "/";
  else if (!s && !e.ctrlKey && e.key.length === 1) s = e.key;
  if (!s) return;
  e.preventDefault();
  sendText(e.altKey && s !== "\x03" ? altSeq(s) : s);
}
canvas.addEventListener("keydown", onScreenKey);
canvas.addEventListener("click", () => canvas.focus());

// The canvas's mouse: the pointer device (web/web.c web_pointer; op = the
// PTR_* kinds of common/platform.h). Positions are framebuffer pixels.
function sendPtr(op, a, b) { if (W && !stopped) W.postMessage({ t: "ptr", op, a, b }); }
function ptrAt(e, el = canvas) {
  const r = el.getBoundingClientRect();
  return [Math.floor((e.clientX - r.left) * el.width / r.width), Math.floor((e.clientY - r.top) * el.height / r.height)];
}
const BUTTON = [0, 2, 1]; // DOM left, middle, right -> device bit 0 left, 1 right, 2 middle
canvas.addEventListener("pointermove", (e) => sendPtr(1, ...ptrAt(e)));
canvas.addEventListener("pointerdown", (e) => {
  if (e.button > 2) return;
  canvas.setPointerCapture(e.pointerId);
  sendPtr(1, ...ptrAt(e));
  sendPtr(2, BUTTON[e.button], 1);
});
canvas.addEventListener("pointerup", (e) => { if (e.button <= 2) sendPtr(2, BUTTON[e.button], 0); });
canvas.addEventListener("pointerenter", (e) => { sendPtr(4, 0, 0); sendPtr(1, ...ptrAt(e)); });
canvas.addEventListener("pointerleave", () => sendPtr(5, 0, 0));
canvas.addEventListener("contextmenu", (e) => e.preventDefault());
canvas.addEventListener("selectstart", (e) => e.preventDefault()); // (iPad: a long press selects otherwise)
let wheelY = 0, wheelX = 0; // pixel deltas, one notch per 100 px (one line = one notch)
canvas.addEventListener("wheel", (e) => {
  e.preventDefault();
  const k = e.deltaMode === 0 ? 1 : 100;
  wheelY += e.deltaY * k; wheelX += e.deltaX * k;
  const ny = Math.trunc(wheelY / 100), nx = Math.trunc(wheelX / 100);
  if (!ny && !nx) return;
  wheelY -= ny * 100; wheelX -= nx * 100;
  sendPtr(3, -ny, nx); // > 0: away from the user (DOM deltaY < 0)
}, { passive: false });

// ---------------------------------------------------------------- screen
// Changed rows from the worker, already RGBA: into the machine's own
// canvas, and onto the screen when it is the selected one.
function paintInto(mc, m) {
  const first = !mc.painted, sized = mc.off.width !== m.w || mc.off.height !== m.h;
  if (sized) { mc.off.width = m.w; mc.off.height = m.h; }
  mc.painted = true;
  mc.off.getContext("2d").putImageData(new ImageData(m.data, m.w, m.rows), 0, m.y0);
  if (mc === selected()) paint(m);
  if (tileOn()) { if (first) drawTiles(); else if (sized) layoutTiles(); }
}
function paint(m) {
  let resized = false;
  if (canvas.width !== m.w || canvas.height !== m.h) { canvas.width = m.w; canvas.height = m.h; resized = true; }
  if (screenPanel.classList.contains("collapsed")) {
    screenPanel.classList.remove("collapsed");
    resized = true;
  }
  if (resized) fitScreen();
  ctx.putImageData(new ImageData(m.data, m.w, m.rows), 0, m.y0);
}

// ---------------------------------------------------------------- screen size
// The framebuffer is drawn with 1-pixel bitmap fonts: they stay legible only
// when every framebuffer pixel becomes a whole number of device pixels, drawn
// nearest-neighbour (play.css). The canvas's width/height attributes stay the
// framebuffer size (paint()); only its CSS size is set here.
//   auto  the largest whole number of device pixels per framebuffer pixel
//         that fits the panel (and the window's height), as long as that is
//         at least 3/4 of a CSS pixel; else a fractional fit
//   fill  fit the panel at any scale (uneven pixels; averaged below 1)
//   1, 2  U or 2U device pixels per framebuffer pixel, where U is
//         devicePixelRatio rounded (one CSS pixel, kept whole); the box scrolls
// ws and StrataOS (presets with fitScreen) get a framebuffer size chosen at
// start to show whole at 1x: see screenGeometry().
const screenBox = $("screen-box"), fullBtn = $("full");
const SCALES = ["auto", "fill", "1", "2"], SCALE_KEY = "strata-play-scale";
let scaleMode = "auto";
try { const v = localStorage.getItem(SCALE_KEY); if (SCALES.includes(v)) scaleMode = v; } catch (e) { /* no storage */ }

const dpr = () => window.devicePixelRatio || 1;
const unitPx = () => Math.max(1, Math.round(dpr())); // device pixels per framebuffer pixel at 1x
const fsElement = () => document.fullscreenElement || document.webkitFullscreenElement || null;
const READABLE = 0.75; // CSS pixels per framebuffer pixel below which the fonts are too small

// The room for the screen, in CSS pixels: the whole display in full screen;
// else the panel's width and the window's height under the site's sticky
// nav and the panel's tag.
function screenRoom() {
  if (fsElement() === screenBox) return { w: screenBox.clientWidth, h: screenBox.clientHeight, full: true };
  const nav = document.querySelector("nav.top"), tag = screenPanel.querySelector(".tag");
  const above = (nav ? nav.offsetHeight : 0) + tag.offsetHeight + 8;
  return { w: screenPanel.clientWidth, h: Math.max(240, innerHeight - above), full: false };
}

// CSS pixels per framebuffer pixel for the current mode and room.
function screenScale(fw, fh, room) {
  const d = dpr();
  if (scaleMode === "1" || scaleMode === "2") return unitPx() * Number(scaleMode) / d;
  const fitCss = Math.min(room.w / fw, room.h / fh);
  if (scaleMode === "fill") return fitCss;
  const both = Math.floor(fitCss * d + 1e-6);              // whole device pixels, fits both ways
  if (both >= 1 && both / d >= READABLE) return both / d;
  const wide = Math.floor(room.w / fw * d + 1e-6);         // fits the width only: the page scrolls
  if (!room.full && wide >= 1 && wide / d >= READABLE) return wide / d;
  return fitCss;
}

function fitScreen() {
  if (tileOn()) { layoutTiles(); return; }
  if (screenPanel.classList.contains("collapsed")) return;
  const fw = canvas.width, fh = canvas.height, d = dpr(), room = screenRoom();
  const css = screenScale(fw, fh, room), w = fw * css, h = fh * css;
  canvas.style.width = w + "px";
  canvas.style.height = h + "px";
  canvas.classList.toggle("smooth", css * d < 1 - 1e-6);
  // centred, with its corner on a whole device pixel (else even a whole
  // scale samples between pixels)
  const box = screenBox.getBoundingClientRect();
  const snap = (start, free) => Math.max(0, Math.round((start + Math.max(0, free) / 2) * d) / d - start);
  canvas.style.marginLeft = snap(box.left, box.width - w) + "px";
  canvas.style.marginTop = snap(box.top, room.full ? box.height - h : 0) + "px";
  const n = css * d, whole = Math.abs(n - Math.round(n)) < 1e-6;
  $("geom").textContent = `${fw}x${fh} XRGB8888 · live scanout · ${Math.round(css * 100)}%` +
    (whole ? "" : n < 1 ? " (averaged)" : " (uneven)") + " · click to type here";
}

// A framebuffer size (the emulator's -r WxH) for programs that adapt to it:
// the largest that shows whole at 1x (U device pixels per pixel; a smaller
// U only while that stays readable), at most the 1280x800 ws is designed
// at, at least the 1152 columns ws's status strip needs (narrower, its
// labels overlap) and 560 rows. When even that does not fit, Auto scales
// the display down instead.
function screenGeometry(minW = 640, minH = 400, maxW = 1280, maxH = 800) {
  const d = dpr(), room = screenRoom();
  for (let k = unitPx(); k >= 1 && k / d >= READABLE; k--) {
    const w = Math.min(maxW, Math.floor(room.w * d / k / 8) * 8);
    if (w < minW) continue;
    const h = Math.min(maxH, Math.floor(room.h * d / k / 2) * 2, Math.floor(w * 10 / 16 / 2) * 2);
    return `${w}x${Math.max(minH, h)}`;
  }
  return `${minW}x${Math.max(minH, Math.min(720, Math.floor(minW * room.h / room.w / 2) * 2))}`;
}

function setScale(mode) {
  scaleMode = mode;
  try { localStorage.setItem(SCALE_KEY, mode); } catch (e) { /* no storage */ }
  for (const b of document.querySelectorAll(".seg[data-scale]")) b.classList.toggle("on", b.dataset.scale === mode);
  fitScreen();
}
for (const b of document.querySelectorAll(".seg[data-scale]"))
  b.addEventListener("click", () => { setScale(b.dataset.scale); canvas.focus({ preventScroll: true }); });
setScale(scaleMode);
new ResizeObserver(() => fitScreen()).observe(screenPanel);
addEventListener("resize", () => fitScreen()); // also a zoom (devicePixelRatio) change
screenBox.addEventListener("click", () => canvas.focus({ preventScroll: true }));

// Full screen: the box (the canvas centred on black) at the same scaling;
// keys keep going to the canvas; Esc leaves (the browser does that). The
// button is hidden where the API is missing or refused (iPhone Safari).
const fsAvailable = !!(document.fullscreenEnabled || document.webkitFullscreenEnabled) &&
  !!(screenBox.requestFullscreen || screenBox.webkitRequestFullscreen);
fullBtn.hidden = !fsAvailable;
fullBtn.addEventListener("click", () => {
  canvas.focus({ preventScroll: true });
  if (fsElement()) return;
  try {
    const p = screenBox.requestFullscreen ? screenBox.requestFullscreen({ navigationUI: "hide" })
                                          : screenBox.webkitRequestFullscreen();
    if (p && p.catch) p.catch(() => {});
  } catch (e) { /* refused */ }
});
for (const ev of ["fullscreenchange", "webkitfullscreenchange"])
  document.addEventListener(ev, () => { fitScreen(); canvas.focus({ preventScroll: true }); });

// ---------------------------------------------------------------- running
function outText(s) { term.write(s, () => term.scrollToBottom()); }

function stopCurrent() {
  for (const mc of machines) {
    if (mc.worker) mc.worker.terminate();
    if (mc.member) mc.member.close();
  }
  machines.length = 0;
  sel = -1;
  StrataLan.reset();
  lanMembers = [];
  W = null;
  stopped = true;
  StrataJIT.disarm();
  drawMachines();
}

function setStopped(msg) {
  stopped = true;
  StrataJIT.disarm();
  $("brk").disabled = true;
  statusEl.classList.add("stopped");
  statusEl.textContent = msg;
}
// A machine's status: kept, and shown when it is the selected one.
function setStatus(mc, text, isStopped) {
  mc.text = text;
  mc.textStopped = !!isStopped;
  if (isStopped) mc.stopped = true;
  if (mc === selected()) {
    if (isStopped) setStopped(text);
    else { statusEl.classList.remove("stopped"); statusEl.textContent = text; }
  }
  drawMachines();
}

function fmtTime(us) {
  const s = us / 1e6;
  return s < 60 ? s.toFixed(2) + " s" : `${Math.floor(s / 60)} min ${(s % 60).toFixed(0)} s`;
}
function statusLine(mc) {
  const stat = mc ? mc.stat : null, mips = mc ? mc.mips : 0;
  if (!stat) return "";
  const { steps, cores, live, now, jit, rtl } = stat;
  if (rtl) // steps are clock cycles
    return `${(mips * 1000).toFixed(0)} kHz simulated clock (RTL, Verilator) · ${live}/${cores} cores live · ` +
           `machine time ${fmtTime(now)} · ` +
           (steps < 1e6 ? `${steps} cycles` : `${(steps / 1e6).toFixed(1)}M cycles`);
  return `${mips.toFixed(1)} MIPS (${jit ? "JIT" : "interpreter"}) · ${live}/${cores} cores live · ` +
         `machine time ${fmtTime(now)} · ` +
         (steps < 1e6 ? `${steps} instructions` : `${(steps / 1e6).toFixed(1)}M instructions`);
}

// The sound device: the worker posts the samples the guest wrote (mono, 16
// bits); each batch is scheduled right after the one before, a little ahead
// of now. A browser gives a page sound only after a key or a click on it:
// until then the samples are dropped. If the machine runs ahead of the
// clock, what would play more than half a second late is dropped too.
let audioCtx = null, audioNext = 0;
function audioWake() {
  try {
    if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
    if (audioCtx.state === "suspended") audioCtx.resume();
  } catch (e) { audioCtx = null; }
}
for (const ev of ["keydown", "pointerdown"]) addEventListener(ev, audioWake, true);
function playAudio(m) {
  if (!audioCtx || audioCtx.state !== "running" || !m.data.length) return;
  const now = audioCtx.currentTime;
  if (audioNext < now + 0.03) audioNext = now + 0.03;
  if (audioNext > now + 0.5) return;
  const buf = audioCtx.createBuffer(1, m.data.length, m.rate);
  const ch = buf.getChannelData(0);
  for (let i = 0; i < m.data.length; i++) ch[i] = m.data[i] / 32768;
  const src = audioCtx.createBufferSource();
  src.buffer = buf;
  src.connect(audioCtx.destination);
  src.start(audioNext);
  audioNext += m.data.length / m.rate;
}


function onWorker(w, m) {
  const mc = machines.find((x) => x.worker === w);
  if (!mc) return; // a worker already replaced
  const isSel = mc === selected();
  switch (m.t) {
  case "out":
    mc.hist.push(m.data);
    mc.histLen += m.data.length;
    while (mc.histLen > HIST_MAX && mc.hist.length > 1) mc.histLen -= mc.hist.shift().length;
    if (isSel) term.write(m.data, () => term.scrollToBottom());
    if (mc.typeAtPrompt) { // a preset's command, typed at the shell's first prompt
      mc.promptTail = (mc.promptTail + new TextDecoder().decode(m.data)).slice(-16);
      if (mc.promptTail.includes("strata$ ")) {
        w.postMessage({ t: "input", data: new TextEncoder().encode(mc.typeAtPrompt) });
        mc.typeAtPrompt = null;
      }
    }
    break;
  case "paint": paintInto(mc, m); break;
  case "audio": if (isSel) playAudio(m); break;
  case "pkt": if (mc.member) mc.member.send(m.data); break;
  case "started":
    mc.last = { t: performance.now(), steps: 0 };
    mc.runStart = mc.last.t;
    setStatus(mc, "running");
    break;
  case "status": {
    const t = performance.now();
    mc.stat = m;
    if (isSel) { stat = m; canvas.style.cursor = m.ptr ? "none" : ""; } // the guest draws its own
    mc.mips = (m.steps - mc.last.steps) / ((t - mc.last.t) * 1000);
    mc.last = { t, steps: m.steps };
    setStatus(mc, "running · " + statusLine(mc));
    break;
  }
  case "stopped": {
    const what = m.state === 1 ? (m.faulted ? "halted (a core faulted)" : "every core halted")
               : m.state === 2 ? "deadlock: every live core is blocked" : m.state === 4 ? "timeout" : "stopped";
    const secs = (performance.now() - mc.runStart) / 1000;
    mc.stat = m;
    mc.mips = m.steps / secs / 1e6; // the average over the run
    setStatus(mc, `${what} after ${secs.toFixed(1)} s · ${statusLine(mc)} · Reset to run again`, true);
    break;
  }
  case "net": mc.note = m.text; if (isSel) $("netnote").textContent = m.text; break;
  case "http": if (isSel) vmAnswer(m); break;
  case "ports": if (isSel) vmPorts(m.listening); break;
  case "exit": setStatus(mc, `exited (${m.code})`, true); break;
  case "error": setStatus(mc, "error: " + m.msg, true); break;
  }
}

async function run(key) {
  const p = PRESETS[key];
  stopCurrent();
  current = key;
  stat = null;
  mips = 0;
  for (const b of document.querySelectorAll(".preset")) b.classList.toggle("on", b.dataset.preset === key);
  $("demos-wrap").hidden = !p.demos;
  $("reset").disabled = false;
  $("brk").disabled = false;
  statusEl.classList.remove("stopped");
  statusEl.textContent = "loading…";
  const rtl = machine() === "rtl";
  jitBox.disabled = rtl;
  showAbout(p, rtl);
  screenPanel.classList.add("collapsed");
  $("geom").textContent = "no framebuffer output yet";
  ctx.fillStyle = "#000";
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  term.write("\x1bc"); // reset, in order with the writes still queued
  await startMachine(key, 0);
  if (p.screenKeys) canvas.focus(); else term.focus();
}

// One machine of the preset: its record, its LAN membership (a network
// of several machines: lan.js), its worker. idx names it (alpha, beta, ...).
async function startMachine(key, idx) {
  const p = PRESETS[key], rtl = machine() === "rtl", net = netChoice();
  const lan = !rtl && p.net && LAN_MODES.includes(net.mode);
  const mc = { idx, name: NAMES[idx], n: 0, worker: null, stopped: false, hist: [], histLen: 0, off: document.createElement("canvas"),
               stat: null, last: { t: 0, steps: 0 }, mips: 0, runStart: 0, text: "loading…", textStopped: false,
               typeAtPrompt: !rtl && p.type || null, promptTail: "", member: null, note: "" };
  machines.push(mc);
  if (machines.length === 1 || sel < 0) select(machines.length - 1);
  else drawMachines();
  const files = lan ? p.files.map((f) => LAN_DISKS[f] || f) : p.files;
  const pargs = lan ? p.args.map((a) => LAN_DISKS[a] || a) : p.args;
  const netArgs = lan ? ["-N", "web"] : ["-N", net.mode === "relay" ? "web,nat" : "peer"];
  const args = rtl ? rtlArgs(p)
             : [jitBox.checked ? "-J" : "-j", ...(p.fitScreen ? ["-r", screenGeometry()] : []), ...netArgs,
                ...(p.sound ? ["-a"] : []), ...pargs];
  const say = (s) => { mc.hist.push(enc.encode(s)); mc.histLen += s.length; if (mc === selected()) outText(s); };
  say(`\x1b[2m$ ${rtl ? "strata-rtl" : "strata-emu"} ${args.join(" ")}\x1b[0m\n`);
  try {
    if (lan) {                                          // the hello first: the machine starts knowing its number
      say(`\x1b[2m${lanWhere(net)}\x1b[0m\n`);
      mc.member = await StrataLan.join(net.mode, net, { name: mc.name, want: net.mode === "page" ? idx + 1 : 0, key: idx });
      if (!machines.includes(mc)) { mc.member.close(); return; }   // (reset meanwhile)
      mc.n = mc.member.n;
      mc.name = mc.member.name;
      say(`\x1b[2mon the LAN: ${mc.name}.lan, 10.0.0.${mc.n}\x1b[0m\n`);
      mc.member.on.packet = (pk) => { if (mc.worker) { const data = pk.slice(); mc.worker.postMessage({ t: "pkt", data }, [data.buffer]); } };
      mc.member.on.members = (list) => { lanMembers = list; drawMembers(); };
      mc.member.on.closed = () => say("\r\n\x1b[33mthe switch closed the connection: this machine is off the LAN\x1b[0m\r\n");
      mc.member.on.error = (e) => say(`\r\n\x1b[33mthe switch says: ${e}\x1b[0m\r\n`);
      mc.member.on.welcome = (me) => {                // (a new switch: the tabs' moved): the guest takes the new number
        mc.name = me.name; mc.n = me.n; drawMachines();
        if (mc.worker) mc.worker.postMessage({ t: "hint", n: me.n });
      };
      lanMembers = mc.member.members();
      drawMembers();
    }
    const [wasm, ...bufs] = await Promise.all([compileWasm(rtl ? "rtl" : "emu"), ...files.map(fetchFile)]);
    if (current !== key || !machines.includes(mc)) return; // another preset was picked meanwhile
    const w = new Worker("worker.js" + V);
    mc.worker = w;
    if (mc === selected()) { W = w; stopped = false; }
    w.onmessage = (e) => onWorker(w, e.data);
    w.onerror = (e) => setStatus(mc, "error: " + (e.message || "the worker failed"), true);
    if (!rtl && jitBox.checked) StrataJIT.arm(); // until it has run a while (jit.js)
    // the module and the images are copied (structured clone), so Reset can reuse them
    w.postMessage(Object.assign({ t: "start", machine: rtl ? "rtl" : "emu", wasm, files: files.map((name, i) => ({ name, data: bufs[i] })), args,
                                  net: lan ? { mode: "lan", hint: mc.n } : { mode: net.mode, url: net.url } }, JIT_LIMITS));
  } catch (e) {
    setStatus(mc, "error: " + (e && e.message ? e.message : e), true);
  }
}

// ---------------------------------------------------------------- the machines
// The selected machine's console, screen and status are shown; keys go to it.
function select(i) {
  const mc = machines[i];
  if (!mc) return;
  sel = i;
  W = mc.worker;
  stopped = mc.stopped || !mc.worker;
  stat = mc.stat;
  term.write("\x1bc");
  for (const c of mc.hist) term.write(c);
  term.scrollToBottom();
  if (mc.painted) {                                     // its screen; none (yet): the panel folded
    if (canvas.width !== mc.off.width || canvas.height !== mc.off.height) { canvas.width = mc.off.width; canvas.height = mc.off.height; }
    screenPanel.classList.remove("collapsed");
    ctx.drawImage(mc.off, 0, 0);
    fitScreen();
  } else {
    screenPanel.classList.add("collapsed");
    $("geom").textContent = "no framebuffer output yet";
  }
  statusEl.classList.toggle("stopped", mc.textStopped);
  statusEl.textContent = mc.text;
  $("brk").disabled = stopped;
  if (mc.note) $("netnote").textContent = mc.note;
  drawMachines();
}
async function addMachine() {
  const p = PRESETS[current];
  if (!p || !p.net || machines.length >= NAMES.length) return;
  if (!LAN_MODES.includes(netChoice().mode)) {        // one machine's network: the page's LAN instead, from the start
    $("net").value = "page";
    netNote();
    await run(current);
  }
  const used = new Set(machines.map((m) => m.idx));
  let idx = 0;
  while (used.has(idx)) idx++;
  const at = machines.length;
  const started = startMachine(current, idx);
  select(at);
  await started;
}
function removeMachine(i) {
  const mc = machines[i];
  if (!mc || machines.length < 2) return;
  if (mc.worker) mc.worker.terminate();
  if (mc.member) mc.member.close();
  machines.splice(i, 1);
  select(Math.min(sel > i ? sel - 1 : sel, machines.length - 1));
}
function drawMachines() {
  const p = current && PRESETS[current];
  const box = $("machines");
  box.hidden = !p || !p.net || machine() === "rtl";
  const tabs = $("mtabs");
  tabs.textContent = "";
  machines.forEach((mc, i) => {
    const b = document.createElement("button");
    b.type = "button";
    b.className = "mtab" + (i === sel ? " on" : "") + (mc.textStopped ? " halted" : "");
    b.setAttribute("role", "tab");
    b.setAttribute("aria-selected", i === sel ? "true" : "false");
    b.title = mc.text;
    b.textContent = mc.n ? `${mc.name} · 10.0.0.${mc.n}` : mc.name;
    b.addEventListener("click", () => { select(i); (PRESETS[current].screenKeys ? canvas : term).focus(); });
    if (machines.length > 1) {
      const x = document.createElement("span");
      x.className = "mclose";
      x.textContent = "×";
      x.title = "Stop this machine";
      x.addEventListener("click", (e) => { e.stopPropagation(); removeMachine(i); });
      b.appendChild(x);
    }
    tabs.appendChild(b);
  });
  $("addm").disabled = !p || machines.length >= NAMES.length;
  drawTiles();
}

// ---------------------------------------------------------------- tiles
// Every machine's screen at once (as strata-wlan's tiles): their own
// canvases (mc.off, painted live) in a grid, the selected one outlined.
// Fit: the largest scale at which all fit the room together, in the
// best number of columns; else the zoom slider's percent (framebuffer
// pixels per CSS pixel), as many columns as the width takes. A click on a
// tile selects that machine; its keys and pointer go to it.
// (var, and the elements looked up when used: fitScreen runs before this
// part of the file has, at load)
var tiled = false, tileZoom = 0, tileKey = "";         // tileZoom 0: fit; else percent
const TILE_KEY = "strata-play-tiles";
try { const v = JSON.parse(localStorage.getItem(TILE_KEY) || "null"); if (v) { tiled = !!v.on; tileZoom = Number(v.zoom) || 0; } } catch (e) { /* none */ }
function tileOn() { return tiled && machines.length > 1; }
function saveTiles() { try { localStorage.setItem(TILE_KEY, JSON.stringify({ on: tiled, zoom: tileZoom })); } catch (e) { /* none */ } }
function wireTile(mc) {
  const el = mc.off;
  if (el.dataset.wired) return;
  el.dataset.wired = "1";
  el.tabIndex = 0;
  const mine = () => { const i = machines.indexOf(mc); if (i >= 0 && i !== sel) select(i); return i >= 0; };
  el.addEventListener("keydown", onScreenKey);
  el.addEventListener("pointerdown", (e) => {
    if (!mine() || e.button > 2) return;
    el.focus({ preventScroll: true });
    el.setPointerCapture(e.pointerId);
    sendPtr(1, ...ptrAt(e, el));
    sendPtr(2, BUTTON[e.button], 1);
  });
  el.addEventListener("pointermove", (e) => { if (machines[sel] === mc) sendPtr(1, ...ptrAt(e, el)); });
  el.addEventListener("pointerup", (e) => { if (machines[sel] === mc && e.button <= 2) sendPtr(2, BUTTON[e.button], 0); });
  el.addEventListener("pointerleave", () => { if (machines[sel] === mc) sendPtr(5, 0, 0); });
  el.addEventListener("contextmenu", (e) => e.preventDefault());
}
function drawTiles() {
  const tilesEl = $("tiles"), tileBtn = $("tilebtn");
  const p = current && PRESETS[current];
  tileBtn.hidden = !(p && p.net) || machines.length < 2;
  tileBtn.classList.toggle("on", tileOn());
  $("tzoom-wrap").hidden = !tileOn();
  for (const b of document.querySelectorAll(".seg[data-scale]")) b.hidden = tileOn();
  if (!tileOn()) {
    if (!tilesEl.hidden) {
      tilesEl.hidden = true;
      tilesEl.textContent = "";
      tileKey = "";
      canvas.classList.remove("hidden");
      const mc = selected();
      if (mc && mc.painted) select(sel);              // (its screen back on the one canvas)
    }
    return;
  }
  canvas.classList.add("hidden");
  tilesEl.hidden = false;
  if (machines.some((mc) => mc.painted)) screenPanel.classList.remove("collapsed");
  const label = (mc) => (mc.n ? `${mc.name} · 10.0.0.${mc.n}` : mc.name) + (mc.textStopped ? " · stopped" : "");
  const key = machines.map((mc) => `${mc.idx}:${mc.painted ? 1 : 0}`).join(",");
  if (key === tileKey) {                              // the same tiles: their labels and outline only
    machines.forEach((mc, i) => { const f = tilesEl.children[i]; f.firstChild.textContent = label(mc); });
    layoutTiles();
    return;
  }
  tileKey = key;
  tilesEl.textContent = "";
  machines.forEach((mc, i) => {
    const f = document.createElement("figure");
    f.className = "tile" + (i === sel ? " on" : "");
    const l = document.createElement("figcaption");
    l.className = "tlabel";
    l.textContent = label(mc);
    f.appendChild(l);
    if (mc.painted) { wireTile(mc); f.appendChild(mc.off); }
    else {
      const n = document.createElement("div");
      n.className = "tnone";
      n.textContent = "no screen yet";
      f.appendChild(n);
    }
    f.addEventListener("click", (e) => {
      if (machines.indexOf(mc) !== sel) select(machines.indexOf(mc));
      if (mc.painted) mc.off.focus({ preventScroll: true });
    });
    tilesEl.appendChild(f);
  });
  layoutTiles();
}
function layoutTiles() {
  const tilesEl = $("tiles"), tzoomEl = $("tzoom");
  if (!tileOn() || tilesEl.hidden) return;
  const n = machines.length, d = dpr(), room = screenRoom(), GAP = 8, LABEL = 22;
  const fw = Math.max(320, ...machines.map((mc) => mc.painted ? mc.off.width : 0));
  const fh = Math.max(200, ...machines.map((mc) => mc.painted ? mc.off.height : 0));
  let css, cols;
  if (!tileZoom) {                                    // fit: the best column count
    css = 0; cols = 1;
    for (let c = 1; c <= n; c++) {
      const r = Math.ceil(n / c);
      const k = Math.min((room.w - GAP * (c + 1)) / c / fw, (room.h - GAP * (r + 1) - LABEL * r) / r / fh);
      if (k > css) { css = k; cols = c; }
    }
    const whole = Math.floor(css * d + 1e-6) / d;     // whole device pixels when that stays readable
    if (whole >= READABLE) css = whole;
  } else {
    css = tileZoom / 100;
    cols = Math.max(1, Math.min(n, Math.floor((room.w - GAP) / (fw * css + GAP))));
  }
  tilesEl.style.gridTemplateColumns = `repeat(${cols}, max-content)`;
  for (const mc of machines) {
    if (!mc.painted) continue;
    mc.off.style.width = mc.off.width * css + "px";
    mc.off.style.height = mc.off.height * css + "px";
    mc.off.classList.toggle("smooth", css * d < 1 - 1e-6);
  }
  tzoomEl.value = String(Math.round(css * 100));
  $("tfit").classList.toggle("on", !tileZoom);
  for (const f of tilesEl.children) f.classList.toggle("on", f === tilesEl.children[sel]);
  $("geom").textContent = `${n} machines · tiles · ${Math.round(css * 100)}%` + (tileZoom ? "" : " (fit)") + " · click one to type there";
}
$("tilebtn").addEventListener("click", () => {
  tiled = !tiled;
  saveTiles();
  drawTiles();
  if (!tiled) fitScreen();
});
$("tfit").addEventListener("click", () => { tileZoom = 0; saveTiles(); layoutTiles(); });
$("tzoom").addEventListener("input", () => { tileZoom = Number($("tzoom").value); saveTiles(); layoutTiles(); });
// The LAN's members (from any of this page's machines: they share it); a
// click types a ping of that one into the selected machine.
let lanMembers = [];
function drawMembers() {
  const box = $("members");
  box.textContent = "";
  if (!lanMembers.length) return;
  const l = document.createElement("span");
  l.className = "mlabel";
  l.textContent = "On the LAN";
  box.appendChild(l);
  for (const m of lanMembers) {
    const b = document.createElement("button");
    b.type = "button";
    b.className = "member";
    b.textContent = `${m.name} ${"10.0.0." + m.n}`;
    b.title = `Type "ping -c 3 ${m.name}.lan" into the selected machine`;
    b.addEventListener("click", () => { sendText(`ping -c 3 ${m.name}.lan\n`); term.focus(); });
    box.appendChild(b);
  }
}
$("addm").addEventListener("click", () => addMachine());

// ---------------------------------------------------------------- what is running
// One line on what it is; things to type, as buttons that type them; the
// keys of a program driven by keys, folded; a link to its section of the site.
function showAbout(p, rtl) {
  const esc = (t) => t.replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[c]);
  let h = `<p class="about-line">${esc(p.about)}` +
    (p.link ? ` <a class="about-link" href="${p.link[1]}">${esc(p.link[0])} →</a>` : "") + "</p>";
  if (rtl) h += `<p class="about-rtl">On the RTL simulator: the Verilog, cycle by cycle, ${RTL_CORES} cores and no network. ` +
    `Slow: seconds where the emulator takes milliseconds${p.net ? ", about half a minute to StrataOS's prompt" : ""}.</p>`;
  if (p.tries) h += `<div class="tries"><span>Try</span>` +
    p.tries.map((t) => `<button type="button" class="try" data-t="${esc(t)}" title="Type it">${esc(t)}</button>`).join("") + "</div>";
  if (p.keys) h += `<details class="keys"><summary>Keys</summary><ul>` +
    p.keys.map(([k, d]) => `<li><kbd>${esc(k)}</kbd><span>${esc(d)}</span></li>`).join("") + "</ul></details>";
  aboutEl.innerHTML = h;
  $("netnote").hidden = !p.net;
}
aboutEl.addEventListener("click", (e) => {
  const b = e.target.closest(".try");
  if (!b) return;
  sendText(b.dataset.t + "\n");
  term.focus();
});

// ---------------------------------------------------------------- controls
for (const b of document.querySelectorAll(".preset")) b.addEventListener("click", () => run(b.dataset.preset));
$("reset").addEventListener("click", () => current && run(current));
$("brk").addEventListener("click", () => { sendBreak(); term.focus(); });
jitBox.addEventListener("change", () => {
  if (jitBox.checked) { StrataJIT.forget(); $("jitnote").hidden = true; }
  if (current) run(current);
});
machineSel.addEventListener("change", () => { jitBox.disabled = machine() === "rtl"; if (current) run(current); });

// ---------------------------------------------------------------- the network (net.js, lan.js)
// One machine's: peer, the built-in test peer, and DNS answered over HTTPS by
// Cloudflare or Google; relay, a WebSocket to a tools/netrelay the user runs
// (the real network, through it). A LAN (lan.js): page, this page's
// machines; tab, this page's machines in all of this browser's tabs; switch,
// a WebSocket to a switch the user names (tools/strata-switch.c), with a room.
const LAN_MODES = ["page", "tab", "switch"];
const SWITCH_DEFAULT = "ws://127.0.0.1:8766/";
function netChoice() {
  const mode = $("net").value;
  if (mode === "relay") return { mode, url: $("relay").value.trim() };
  if (mode === "switch") return { mode, url: $("swurl").value.trim() || SWITCH_DEFAULT, room: $("swroom").value.trim(), token: $("swtoken").value };
  return { mode };
}
function lanWhere(c) {
  return c.mode === "page" ? "network: this page's machines" :
         c.mode === "tab" ? "network: this page's machines in all your tabs" :
         `network: the switch at ${c.url}${c.room ? ", room " + c.room : ""}`;
}
function netNote() {
  const c = netChoice();
  $("relay-wrap").hidden = c.mode !== "relay";
  $("switch-wrap").hidden = c.mode !== "switch";
  $("netnote").textContent =
    c.mode === "peer" ? "Network: a test peer at 10.0.0.2 (peer.test); other names through DNS over HTTPS. Add a machine for a LAN." :
    c.mode === "page" ? "Network: this page's machines, 10.0.0.1, 10.0.0.2, … (alpha.lan, beta.lan, …); other names through DNS over HTTPS." :
    c.mode === "tab" ? "Network: this page's machines in every tab of this page in this browser, one LAN (NAME.lan)." :
    c.mode === "switch" ? `Network: the switch at ${c.url}${c.room ? " (room " + c.room + ")" : ""}: every packet of these machines goes through it. ` +
      "On this computer: tools/strata-switch (make lan, make wlan start one), with your desktop machines on the same LAN." :
    c.url ? `Network: through your relay at ${c.url} (NAT 10.0.2.15, DNS 10.0.2.3).` :
    "Network: the WebSocket URL of a relay you run (tools/netrelay), then Enter.";
}
$("net").addEventListener("change", () => {
  netNote();
  if (current && $("net").value !== "relay" && $("net").value !== "switch") run(current);
});
$("relay").addEventListener("keydown", (e) => { if (e.key === "Enter" && current) { netNote(); run(current); } });
for (const id of ["swurl", "swroom", "swtoken"])
  $(id).addEventListener("keydown", (e) => { if (e.key === "Enter") { netNote(); run(current || "os"); } });
$("swconnect").addEventListener("click", () => { netNote(); run(current || "os"); });
// An invitation: this page, set to the same switch and room, running the same preset.
$("invite").addEventListener("click", async () => {
  const c = netChoice(), u = new URL(location.href);
  u.search = "";
  u.searchParams.set("lan", c.url);
  if (c.room) u.searchParams.set("room", c.room);
  if (current) u.searchParams.set("run", current);
  let done = false;
  try { await navigator.clipboard.writeText(u.href); done = true; } catch (e) { /* no clipboard */ }
  $("netnote").textContent = (done ? "Copied: " : "The link: ") + u.href +
    (/^wss?:\/\/(127\.|localhost)/.test(c.url) ? " (it names a switch on this computer: others need one they can reach)" : "");
});
netNote();
// ?lan=URL[&room=R][&run=PRESET]: an invitation. The page connects only once
// the user says so (the URL came from a link, not from them).
const invited = params.get("lan");
if (invited && /^wss?:\/\//.test(invited)) {
  $("net").value = "switch";
  $("swurl").value = invited;
  $("swroom").value = params.get("room") || "";
  netNote();
  const n = $("netnote");
  n.hidden = false;
  n.textContent = `This link puts this page's machine on the network of the switch at ${invited}` +
    (params.get("room") ? ` (room ${params.get("room")})` : "") + ": every packet it sends goes there. ";
  const b = document.createElement("button");
  b.className = "small";
  b.textContent = "Connect";
  b.addEventListener("click", () => { b.remove(); run(PRESETS[params.get("run")] && PRESETS[params.get("run")].net ? params.get("run") : "os"); });
  n.appendChild(b);
}

// ---------------------------------------------------------------- the guest's web server
// sw.js (scope vm/) turns a fetch of vm/PORT/PATH into a raw HTTP request and
// asks this page; the emulator worker has the guest answer it (web_http_*).
// While StrataOS runs, the worker is asked every 3 s which of the web ports
// listen; one that starts listening opens a panel with the page in it.
const VM_PORTS = [80, 8000];
const vmWait = new Map();   // request id -> the Service Worker's MessagePort
let vmSeq = 0;
const vmSeen = {};          // port -> listening (1 / 0 / -1), and whether its panel was shown
if ("serviceWorker" in navigator) {
  navigator.serviceWorker.register("sw.js" + V, { scope: "vm/" }).catch(() => { /* (no panel then) */ });
  navigator.serviceWorker.addEventListener("message", (e) => {
    const m = e.data, port = e.ports[0];
    if (!m || m.t !== "vmhttp" || !port) return;
    if (!W || stopped) { port.postMessage({ error: 502 }); return; }
    const id = ++vmSeq;
    vmWait.set(id, port);
    W.postMessage({ t: "http", id, port: m.port, request: m.request });
  });
}
function vmAnswer(m) {
  const port = vmWait.get(m.id);
  if (!port) return;
  vmWait.delete(m.id);
  if (m.response) port.postMessage({ response: m.response }, [m.response.buffer]);
  else port.postMessage({ error: m.error || 502 });
}
setInterval(() => {
  if (W && !stopped && (current === "os" || current === "osws")) W.postMessage({ t: "ports", ports: VM_PORTS });
}, 3000);
function vmPorts(listening) {
  for (const p of VM_PORTS) {
    const was = vmSeen[p] && vmSeen[p].on;
    const on = listening[p] === 1;
    vmSeen[p] = Object.assign(vmSeen[p] || {}, { on });
    if (on && !was) vmShow(p, !vmSeen[p].shown);
  }
  vmChips();
}

// The windows: one small browser per guest web server (port), all shown
// together, each floating, moved by its title bar and resized by its edges
// and corner (a bottom sheet on a phone, one at a time there), with back /
// forward over its own history (the iframe's history.back() could take the
// play page itself back), an address field, reload, open-in-a-tab and close
// (a chip stays). A click brings a window to the front. They never take the
// focus from the terminal or the screen; each one's place and size are
// remembered.
const vmWins = {};          // port -> { el, port, hist, at, nav }
let vmTop = 50;             // the front window's z-index
let vmChipBox = null;
const VM_GEOM = "strata-play-vm-";
const vmPhone = () => matchMedia("(max-width: 700px)").matches;
function vmUrl(p, path = "/") { return new URL(`vm/${p}${path}`, location.href).href; }
function vmPathOf(href) { // the guest path of a vm/PORT/... URL
  const m = /\/vm\/(\d+)(\/.*)?$/.exec(new URL(href, location.href).pathname);
  return m ? (m[2] || "/") : null;
}
function vmGo(w, path, push = true) {
  w.nav = !push;
  w.el.querySelector("iframe").src = vmUrl(w.port, path.startsWith("/") ? path : "/" + path);
}
function vmButtons(w) {
  w.el.querySelector(".vmback").disabled = w.at <= 0;
  w.el.querySelector(".vmfwd").disabled = w.at >= w.hist.length - 1;
}
function vmFront(w) { w.el.style.zIndex = ++vmTop; }
function vmSaveGeom(w) {
  if (vmPhone()) return;
  const r = w.el.getBoundingClientRect();
  try { localStorage.setItem(VM_GEOM + w.port, JSON.stringify({ l: r.left, t: r.top, w: r.width, h: r.height })); } catch (e) { /* no storage */ }
}
// The guest's page keeps its scrolling: at its ends (or when it cannot
// scroll at all) the wheel would otherwise go on to the play page under the
// panel. Same origin (the Service Worker serves it), so the panel can say so.
function vmContain(frame) {
  let d;
  try { d = frame.contentDocument; } catch (e) { return; }
  if (!d || !d.documentElement) return;
  d.documentElement.style.overscrollBehavior = "contain";
  if (d.body) d.body.style.overscrollBehavior = "contain";
  d.addEventListener("wheel", (e) => {
    // the innermost element under the pointer that can still scroll that way takes it
    for (let n = e.target; n && n.nodeType === 1; n = n.parentElement) {
      const cs = d.defaultView.getComputedStyle(n);
      const canY = /(auto|scroll)/.test(cs.overflowY) || n === d.scrollingElement;
      const canX = /(auto|scroll)/.test(cs.overflowX) || n === d.scrollingElement;
      if (canY && e.deltaY < 0 && n.scrollTop > 0) return;
      if (canY && e.deltaY > 0 && n.scrollTop + n.clientHeight < n.scrollHeight - 1) return;
      if (canX && e.deltaX < 0 && n.scrollLeft > 0) return;
      if (canX && e.deltaX > 0 && n.scrollLeft + n.clientWidth < n.scrollWidth - 1) return;
    }
    e.preventDefault(); // nothing left to scroll here: and not the page below either
  }, { passive: false });
}
function vmBuild(p) {
  const el = document.createElement("section");
  el.className = "vmpanel";
  el.hidden = true;
  el.innerHTML = `<div class="vmbar"><span class="vmtitle"></span>` +
    `<span class="vmbtns"><button class="small vmback" title="Back">←</button>` +
    `<button class="small vmfwd" title="Forward">→</button>` +
    `<button class="small vmreload" title="Reload">↻</button></span>` +
    `<input class="vmaddr" spellcheck="false" autocomplete="off" aria-label="Path on the guest's server">` +
    `<span class="vmbtns"><button class="small vmopen" title="Open in a new tab">↗</button>` +
    `<button class="small vmclose" title="Close (a chip stays)">✕</button></span></div>` +
    `<iframe class="vmframe" title="The guest's web server on port ${p}" tabindex="-1"></iframe>` +
    `<div class="vmgrip" data-e="e"></div><div class="vmgrip" data-e="s"></div><div class="vmgrip" data-e="w"></div>` +
    `<div class="vmgrip" data-e="se"></div><div class="vmgrip" data-e="sw"></div>`;
  document.body.appendChild(el);
  const w = { el, port: p, hist: [], at: -1, nav: false };
  vmWins[p] = w;
  el.querySelector(".vmtitle").textContent = `:${p}`;
  el.querySelector(".vmtitle").title = `The guest's web server on port ${p}: ${vmUrl(p)}`;
  const frame = el.querySelector("iframe"), addr = el.querySelector(".vmaddr");
  // the window's own history: every page the iframe shows, back / forward move in it
  frame.addEventListener("load", () => {
    let path = null;
    try { path = vmPathOf(frame.contentWindow.location.href); } catch (e) { /* not ours */ }
    if (path === null) return;
    vmContain(frame);
    try { frame.contentDocument.addEventListener("pointerdown", () => vmFront(w)); } catch (e) { /* not ours */ }
    if (w.nav) w.nav = false;
    else if (w.hist[w.at] !== path) { w.hist.splice(w.at + 1); w.hist.push(path); w.at = w.hist.length - 1; }
    addr.value = path;
    vmButtons(w);
  });
  el.querySelector(".vmback").addEventListener("click", () => { if (w.at > 0) vmGo(w, w.hist[--w.at], false); vmButtons(w); });
  el.querySelector(".vmfwd").addEventListener("click", () => { if (w.at < w.hist.length - 1) vmGo(w, w.hist[++w.at], false); vmButtons(w); });
  el.querySelector(".vmreload").addEventListener("click", () => { if (w.at >= 0) vmGo(w, w.hist[w.at], false); else vmGo(w, "/"); });
  el.querySelector(".vmopen").addEventListener("click", () => window.open(vmUrl(p, w.hist[w.at] || "/"), "_blank", "noopener"));
  el.querySelector(".vmclose").addEventListener("click", () => { el.hidden = true; vmChips(); });
  addr.addEventListener("keydown", (e) => {
    if (e.key === "Enter") { e.preventDefault(); vmGo(w, addr.value.trim() || "/"); addr.blur(); }
    else if (e.key === "Escape") { addr.value = w.hist[w.at] || "/"; addr.blur(); }
  });
  for (const b of el.querySelectorAll("button")) b.addEventListener("mousedown", (e) => e.preventDefault()); // (no focus)
  el.addEventListener("wheel", (e) => e.preventDefault(), { passive: false }); // the bar and the edges: no page scrolling
  el.addEventListener("pointerdown", () => vmFront(w));
  // moving (by the bar) and resizing (by the grips): the pointer is captured,
  // and the iframes ignore it meanwhile so they cannot swallow the moves
  const track = (e, onMove) => {
    e.preventDefault();
    const t = e.currentTarget;
    t.setPointerCapture(e.pointerId);
    for (const f of document.querySelectorAll(".vmframe")) f.style.pointerEvents = "none";
    const r0 = el.getBoundingClientRect(), x0 = e.clientX, y0 = e.clientY;
    const mv = (ev) => onMove(r0, ev.clientX - x0, ev.clientY - y0);
    const up = () => {
      t.removeEventListener("pointermove", mv);
      t.removeEventListener("pointerup", up);
      t.removeEventListener("pointercancel", up);
      for (const f of document.querySelectorAll(".vmframe")) f.style.pointerEvents = "";
      vmSaveGeom(w);
    };
    t.addEventListener("pointermove", mv);
    t.addEventListener("pointerup", up);
    t.addEventListener("pointercancel", up);
  };
  const place = (l, t, wd, h) => {
    wd = Math.max(280, Math.min(wd, innerWidth));
    h = Math.max(180, Math.min(h, innerHeight));
    l = Math.max(0, Math.min(l, innerWidth - 80));
    t = Math.max(0, Math.min(t, innerHeight - 40));
    Object.assign(el.style, { left: l + "px", top: t + "px", width: wd + "px", height: h + "px", right: "auto", bottom: "auto" });
  };
  w.place = place;
  el.querySelector(".vmbar").addEventListener("pointerdown", (e) => {
    if (e.target.closest("button, a, input") || vmPhone()) return;
    track(e, (r, dx, dy) => place(r.left + dx, r.top + dy, r.width, r.height));
  });
  for (const g of el.querySelectorAll(".vmgrip")) g.addEventListener("pointerdown", (e) => {
    if (vmPhone()) return;
    const edge = g.dataset.e;
    track(e, (r, dx, dy) => {
      let l = r.left, wd = r.width, h = r.height;
      if (edge.includes("e")) wd = r.width + dx;
      if (edge.includes("w")) { wd = r.width - dx; l = r.left + dx; if (wd < 280) l -= 280 - wd; }
      if (edge.includes("s")) h = r.height + dy;
      place(l, r.top, wd, h);
    });
  });
  // where it was last time, else cascaded from the bottom right after the other windows
  let g = null;
  try { g = JSON.parse(localStorage.getItem(VM_GEOM + p) || "null"); } catch (e) { /* no storage */ }
  if (!vmPhone()) {
    if (g) place(g.l, g.t, g.w, g.h);
    else {
      const k = Object.keys(vmWins).length - 1, wd = Math.min(720, innerWidth * 0.92), h = Math.min(500, innerHeight * 0.7);
      place(innerWidth - wd - 24 - 40 * k, innerHeight - h - 24 - 40 * k, wd, h);
    }
  }
  addEventListener("resize", () => { if (!el.hidden && el.style.left) { const r = el.getBoundingClientRect(); place(r.left, r.top, r.width, r.height); } });
  return w;
}
function vmShow(p, open) {
  vmSeen[p].shown = true;
  const w = vmWins[p] || vmBuild(p);
  if (open) {
    if (vmPhone()) for (const q in vmWins) if (+q !== p) vmWins[q].el.hidden = true; // a phone: one sheet at a time
    w.el.hidden = false;
    vmFront(w);
    if (w.at < 0) vmGo(w, "/");
  }
  vmChips();
}
function vmChips() {
  if (!vmChipBox) {
    vmChipBox = document.createElement("div");
    vmChipBox.className = "vmchips";
    document.body.appendChild(vmChipBox);
  }
  vmChipBox.textContent = "";
  for (const p of VM_PORTS) {
    if (!vmSeen[p] || !vmSeen[p].on || (vmWins[p] && !vmWins[p].el.hidden)) continue;
    const c = document.createElement("button");
    c.className = "small vmchip";
    c.textContent = `◉ web :${p}`;
    c.title = `The guest's web server on port ${p}`;
    c.addEventListener("mousedown", (e) => e.preventDefault());
    c.addEventListener("click", () => vmShow(p, true));
    vmChipBox.appendChild(c);
  }
}

fetch("demos/index.txt" + V).then((r) => (r.ok ? r.text() : "")).then((txt) => {
  for (const name of txt.split(/\s+/).filter(Boolean)) {
    const o = document.createElement("option");
    o.value = name;
    o.textContent = name + ".fs";
    $("demos").appendChild(o);
  }
});
async function pasteDemo(name) {
  if (!name || current !== "forth" || !W) return;
  const text = await (await fetch(`demos/${name}.fs` + V)).text();
  sendText(text.replace(/\r\n?/g, "\n"));
  term.focus();
}
$("demos").addEventListener("change", (e) => {
  const name = e.target.value;
  e.target.value = "";
  pasteDemo(name);
});

// ?run=os|ws|gfx|forth|hello|mandel starts one at once; with run=forth,
// &demo=NAME then pastes demos/NAME.fs (the source browser links these)
const want = params.get("run"), demo = params.get("demo");
if (want && PRESETS[want] && !invited)
  run(want).then(() => { if (want === "forth" && demo && /^[\w-]+$/.test(demo)) pasteDemo(demo); });

// ---------------------------------------------------------------- touch keys
// A phone or tablet has no hardware keyboard: the soft keyboard types only
// into text fields, and it has no Alt, Ctrl or Esc. So on a touch screen a
// key bar under the screen sends those, and its Keyboard button focuses a
// hidden field whose input goes to the machine as the canvas keyboard would
// (Ctrl and Alt are sticky for the next key).
(() => {
  const bar = $("touchkeys"), field = $("tkin");
  if (!bar || !matchMedia("(pointer: coarse)").matches) return;
  const unesc = (s) => s.replace(/\\x([0-9a-f]{2})/gi, (_, h) => String.fromCharCode(parseInt(h, 16)))
                        .replace(/\\n/g, "\n").replace(/\\t/g, "\t");
  let ctrl = false, alt = false;
  const mods = () => { for (const b of bar.querySelectorAll(".tk-mod")) b.classList.toggle("on", b.dataset.tk === "ctrl" ? ctrl : alt); };
  const send = (s) => {
    if (ctrl && s.length === 1 && /[a-z@\[\\\]^_ ]/i.test(s)) s = String.fromCharCode(s.toUpperCase().charCodeAt(0) & 31);
    if (alt && s !== "\x03") s = altSeq(s);
    ctrl = alt = false;
    mods();
    sendText(s);
  };
  // show the bar while the screen is shown (StrataOS, ws, gfx, Forth with a screen)
  new MutationObserver(() => { bar.hidden = screenPanel.classList.contains("collapsed"); })
    .observe(screenPanel, { attributes: true, attributeFilter: ["class"] });
  bar.hidden = screenPanel.classList.contains("collapsed");
  let typing = false; // the soft keyboard is up (the field has focus)
  field.addEventListener("focus", () => { typing = true; });
  field.addEventListener("blur", () => { typing = false; });
  const refocus = (was) => { if (was) field.focus({ preventScroll: true }); };
  for (const b of bar.querySelectorAll("button")) {
    b.addEventListener("mousedown", (e) => e.preventDefault()); // (a mouse: keep the field's focus)
    b.addEventListener("click", () => {
      const was = typing; // a tap on a button may take the focus: give it back (the keyboard stays up)
      const tk = b.dataset.tk;
      if (tk === "kbd") { field.focus({ preventScroll: true }); return; }
      if (tk === "ctrl") ctrl = !ctrl, mods();
      else if (tk === "alt") alt = !alt, mods();
      else if (b.dataset.alt) ctrl = false, alt = true, send(unesc(b.dataset.alt)); // an Alt binding
      else send(unesc(b.dataset.send));
      refocus(was);
    });
  }
  field.addEventListener("beforeinput", (e) => {
    e.preventDefault(); // nothing collects in the field; every key goes out at once
    if (e.inputType === "deleteContentBackward") send("\x7f");
    else if (e.inputType === "insertLineBreak" || e.inputType === "insertParagraph") send("\n");
    else if (e.data) for (const ch of e.data) send(ch);
  });
  field.addEventListener("keydown", (e) => { // keys the soft keyboard reports only as keydown
    if (e.key === "Enter") { e.preventDefault(); send("\n"); }
    else if (e.key === "Backspace" && !field.value) { e.preventDefault(); send("\x7f"); }
  });
})();
