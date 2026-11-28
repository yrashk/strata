#!/usr/bin/env node
// The JavaScript switch (site/play/switch.js) served as tools/strata-switch.c
// serves the C one: UDP members (the simulators' -N lan) and WebSocket members
// (pages) on one port, the same flags. For the test lan-switch-js, which runs
// tools/test-lan-switch.py against both and requires the same answers, and for
// test-wasm (WebAssembly machines and a native emulator on one switch).
//
//   node tools/switch-node.mjs [-a ADDRESS] [-p PORT] [-t TOKEN] [-i IDLE] [-k KEEP]
//                              [-x EXIT] [-r PACKETS] [-b BYTES] [-q]
//
// (no NAT uplink: -n is the C switch's alone)
import { createRequire } from "node:module";
import dgram from "node:dgram";
import http from "node:http";
import crypto from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const { create } = createRequire(import.meta.url)(path.join(here, "../site/play/switch.js"));

const a = process.argv.slice(2);
let addr = "127.0.0.1", port = 8766, token = null, idle = 60, keep = 600, exitAfter = 0, pps = 20000, bps = 50e6, quiet = false;
for (let i = 0; i < a.length; i++) {
  const v = a[i + 1];
  switch (a[i]) {
  case "-q": quiet = true; continue;
  case "-a": addr = v; break;
  case "-p": port = +v; break;
  case "-t": token = v; break;
  case "-i": idle = +v; break;
  case "-k": keep = +v; break;
  case "-x": exitAfter = +v; break;
  case "-r": pps = +v; break;
  case "-b": bps = +v; break;
  default:
    console.error("usage: switch-node.mjs [-a ADDRESS] [-p PORT] [-t TOKEN] [-i IDLE] [-k KEEP] [-x EXIT] [-r PACKETS] [-b BYTES] [-q]");
    process.exit(2);
  }
  i++;
}
const log = quiet ? null : (s) => process.stderr.write(s + "\n");
const sw = create({ token, idleMs: idle * 1000, keepMs: keep * 1000, pps, bps, log });
const isLocal = (ip) => /^127\.|^::1$|^::ffff:127\./.test(ip);

// ---- UDP members: one per source address
const udp = dgram.createSocket("udp4");
udp.on("message", (msg, rinfo) => {
  const key = `${rinfo.address}:${rinfo.port}`;
  let m = sw.byKey(key);
  const d = new Uint8Array(msg.buffer, msg.byteOffset, msg.length);
  if (!m) {
    if (d.length < 2 || d[0] !== 0 || d[1] !== 72) return;   // strangers: only a hello
    m = sw.connect({ kind: "udp", key, from: key, local: isLocal(rinfo.address),
                     send: (b) => udp.send(b, rinfo.port, rinfo.address) });
  }
  m.message(d);
});

// ---- WebSocket members (RFC 6455, no extensions)
const server = http.createServer((req, res) => {
  res.writeHead(426, { "Content-Length": "0", Connection: "close" });
  res.end();
});
server.on("upgrade", (req, sock) => {
  const k = req.headers["sec-websocket-key"];
  if (!k) { sock.destroy(); return; }
  const acc = crypto.createHash("sha1").update(k + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
  sock.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acc}\r\n\r\n`);
  sock.setNoDelay(true);
  const m = sw.connect({ kind: "ws", local: isLocal(sock.remoteAddress || ""), send(b) {
    const h = b.length < 126 ? Buffer.from([0x82, b.length]) : Buffer.from([0x82, 126, b.length >> 8, b.length & 255]);
    sock.write(Buffer.concat([h, Buffer.from(b)]));
  } });
  let buf = Buffer.alloc(0);
  sock.on("data", (chunk) => {
    buf = Buffer.concat([buf, chunk]);
    for (;;) {
      if (buf.length < 2) return;
      const op = buf[0] & 15, masked = buf[1] >> 7;
      let len = buf[1] & 127, o = 2;
      if (len === 126) { if (buf.length < 4) return; len = buf.readUInt16BE(2); o = 4; }
      else if (len === 127 || len > 4096) { m.close("sent too long a message"); sock.destroy(); return; }
      const mk = masked ? buf.subarray(o, o + 4) : null;
      if (masked) o += 4;
      if (buf.length < o + len) return;
      const d = Uint8Array.from(buf.subarray(o, o + len));
      if (mk) for (let i = 0; i < d.length; i++) d[i] ^= mk[i & 3];
      buf = buf.subarray(o + len);
      if (op === 2 || op === 0) m.message(d);
      else if (op === 8) { sock.end(Buffer.from([0x88, 0])); m.close("left"); return; }
      else if (op === 9) sock.write(Buffer.concat([Buffer.from([0x8a, d.length]), Buffer.from(d)]));
    }
  });
  sock.on("close", () => m.close("left"));
  sock.on("error", () => m.close("left"));
});

udp.on("error", (e) => { console.error(`switch-node: cannot listen on ${addr}:${port}: ${e.message}`); process.exit(1); });
server.on("error", (e) => { console.error(`switch-node: cannot listen on ${addr}:${port}: ${e.message}`); process.exit(1); });
udp.bind(port, addr, () => server.listen(port, addr, () => {
  if (log) log(`switch-node: on ${addr}:${port} (UDP for the simulators: -N lan:${addr}:${port}; pages: ws://${addr}:${port}/)`);
}));
let emptySince = Date.now();
setInterval(() => {
  sw.tick();
  if (sw.count()) emptySince = Date.now();
  else if (exitAfter && Date.now() - emptySince > exitAfter * 1000) process.exit(0);
}, 200);
