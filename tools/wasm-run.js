#!/usr/bin/env node
// Runs the WebAssembly build of strata-emu (make wasm: web/web.c, the same
// module the play page's worker runs) under node, with the desktop
// emulator's flags:
//
//   node tools/wasm-run.js build/web/strata-emu.js [strata-emu flags] image.stx
//
// Files named on the command line (the image, -d disk, -i input) are
// copied into the module's in-memory file system; -F frame.ppm and
// -t trace.txt are copied back out at the end. Console output goes to
// stdout, the emulator's messages to stderr, and the exit status is the
// desktop emulator's (1 after a fault, a deadlock or a timeout). There is
// no terminal input: without -i the console reads nothing (as with
// </dev/null). -J runs the WebAssembly JIT, -j the interpreter.
// Environment: STRATA_JIT_HOT=n (see below), STRATA_JIT_STAT=1 (print the
// number of translated regions at exit), STRATA_MEM=1 (print the size of
// the module's memory at exit), STRATA_JIT_BUDGET=n (at most n translated
// regions alive, as on iOS). With -N peer the guest's DNS
// queries go to site/play/net.js as on the play page: to the real DNS-over-
// HTTPS services, or, with STRATA_DOH_STUB='{"Status":0,"Answer":[...]}', to
// a fetch that answers every query with that JSON (the tests). With
// -N web,nat and STRATA_RELAY=ws://... the guest's packets go to that relay
// (tools/netrelay: the page's "relay" mode); with -N web and
// STRATA_LAN=ws://HOST:PORT/ the machine joins that switch's LAN
// (tools/strata-switch.c or tools/switch-node.mjs: the page's "a switch"
// mode) as STRATA_LAN_NAME (STRATA_LAN_IP: the number it asks for). STRATA_HTTP=PORT:PATH: once the guest
// listens on PORT (web_port_listening), one GET of PATH through the page's
// own connection calls (web_http_*, as sw.js uses them); the response goes
// to the file STRATA_HTTP_OUT.
"use strict";
const fs = require("fs");
const path = require("path");

const [modPath, ...argv] = process.argv.slice(2);
if (!modPath || !argv.length) {
  console.error("usage: node tools/wasm-run.js strata-emu.js [flags] image.stx");
  process.exit(2);
}
const WITH_ARG = new Set(["-c", "-t", "-m", "-d", "-i", "-b", "-T", "-g", "-F", "-z", "-r", "-N"]);
const inputs = [], outputs = [], args = [];
let haveInput = false;
for (let i = 0; i < argv.length; i++) {
  const a = argv[i];
  if (WITH_ARG.has(a) && i + 1 < argv.length) {
    const v = argv[++i];
    if (a === "-i" || a === "-d") { inputs.push([`/in${i}`, v]); args.push(a, `/in${i}`); haveInput |= a === "-i"; }
    else if (a === "-F" || a === "-t") { outputs.push([`/out${i}`, v]); args.push(a, `/out${i}`); }
    else args.push(a, v);
  } else if (!a.startsWith("-")) { inputs.push([`/in${i}`, v_of(a)]); args.push(`/in${i}`); }
  else args.push(a);
}
function v_of(a) { return a; }
if (!haveInput) { inputs.push(["/empty", null]); args.unshift("-i", "/empty"); }

function write(fd, bytes) { if (bytes.length) fs.writeSync(fd, Buffer.from(bytes)); }

(async () => {
  let out = [], err = [];
  const cfg = {
    noInitialRun: true,
    locateFile: (f) => path.join(path.dirname(path.resolve(modPath)), f),
    preRun: [(mod) => (mod || cfg).FS.init(() => null,
      (b) => { if (b !== null && b !== undefined) out.push(b & 255); },
      (b) => { if (b !== null && b !== undefined) err.push(b & 255); })],
    print: (s) => fs.writeSync(1, s + "\n"),
    printErr: (s) => fs.writeSync(2, s + "\n"),
  };
  const M = await require(path.resolve(modPath))(cfg);
  for (const [name, host] of inputs) M.FS.writeFile(name, host === null ? new Uint8Array(0) : fs.readFileSync(host));
  const flush = () => { write(1, out); write(2, err); out = []; err = []; };
  let rc = M.callMain(args);
  // STRATA_JIT_HOT=n: translate a pc after n visits (default 24; 1 = everything; 0 = also no tail calls)
  if (process.env.STRATA_JIT_HOT !== undefined) M._jit_wasm_set_hot(+process.env.STRATA_JIT_HOT);
  if (process.env.STRATA_JIT_BUDGET) M._jit_wasm_set_budget(+process.env.STRATA_JIT_BUDGET);
  if (process.env.STRATA_MEM) process.on("exit", () => fs.writeSync(2, `memory: ${(M.HEAPU8.length / 1048576).toFixed(1)} MiB\n`));
  if (process.env.STRATA_JIT_STAT) process.on("exit", () => fs.writeSync(2, `jit: ${M._jit_wasm_stat(0)} regions, tail calls ${M._jit_wasm_stat(1) ? "on" : "off"}\n`));
  flush();
  if (rc) process.exit(rc);
  const nmode = args[args.indexOf("-N") + 1] || "";
  const net = require(path.join(__dirname, "../site/play/net.js"));
  const peer = args.includes("-N") && /^peer/.test(nmode);
  const web = args.includes("-N") && /^web/.test(nmode);
  let link = null, member = null;
  if (web && process.env.STRATA_LAN) {
    member = await net.join(await net.wsTransport(process.env.STRATA_LAN),
                            { name: process.env.STRATA_LAN_NAME || "", want: +(process.env.STRATA_LAN_IP || 0) });
    net.attach(M, () => {}, member);
    fs.writeSync(2, `lan: ${member.name}, 10.0.0.${member.n}, on the switch at ${process.env.STRATA_LAN}\n`);
  } else if (web) link = net.link(M, () => {}, (t) => fs.writeSync(2, t + "\n"), { mode: "relay", url: process.env.STRATA_RELAY });
  const httpWant = process.env.STRATA_HTTP;
  let httpStep = null;
  if (httpWant) {
    const [hp, ...hpath] = httpWant.split(":");
    const port = +hp, buf = M._malloc(65536);
    let cid = -1, got = [], done = false;
    httpStep = () => {
      if (done) return;
      if (cid < 0) {
        if (M._web_port_listening(port) !== 1) return;
        cid = M._web_http_open(port);
        const rq = Buffer.from(`GET ${hpath.join(":") || "/"} HTTP/1.0\r\nHost: localhost\r\n\r\n`);
        M.HEAPU8.set(rq, buf);
        M._web_http_send(cid, buf, rq.length);
        return;
      }
      for (;;) {
        const n = M._web_http_recv(cid, buf, 65536);
        if (n > 0) { got.push(Buffer.from(M.HEAPU8.slice(buf, buf + n))); continue; }
        if (n === 0) { done = true; M._web_http_close(cid); fs.writeFileSync(process.env.STRATA_HTTP_OUT || "/dev/stderr", Buffer.concat(got)); }
        break;
      }
    };
  }
  if (peer || web || httpStep) {   // (also with a LAN: its packets come in promises too)
    const stub = process.env.STRATA_DOH_STUB;
    const fetchFn = stub ? async () => ({ ok: true, json: async () => JSON.parse(stub) }) : globalThis.fetch;
    if (peer) net.peer(M, () => {}, fetchFn);
    // the answers come in promises: let them run between slices
    while (M._web_run(50) >= 0) { flush(); if (httpStep) httpStep(); await new Promise((r) => setImmediate(r)); }
    if (link) link.stop();
    if (member) member.close();
  } else while (M._web_run(1000) >= 0) flush(); // (an interactive wait cannot end here: there is no input)
  M._web_finish();
  flush();
  for (const [name, host] of outputs) {
    try { fs.writeFileSync(host, M.FS.readFile(name)); } catch (e) { /* not written (no frame presented) */ }
  }
  const state = M._web_stat(5); // 1 halted, 2 deadlock, 4 timeout
  process.exit(state === 1 ? (M._web_stat(7) ? 1 : 0) : 1);
})().catch((e) => { console.error(e); process.exit(2); });
