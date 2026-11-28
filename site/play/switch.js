// The switch of tools/strata-switch.c in JavaScript, for the play page (its
// machines, its tabs) and node (tools/switch-node.mjs, which serves it on UDP
// and WebSocket like the C one; the test lan-switch-js drives both with the
// same script and requires the same answers). The protocol and the rules are
// the C switch's: read its header. What differs: no NAT uplink (a page cannot
// open sockets); instead an optional DNS hook answers names that are not the
// LAN's (the page asks DNS over HTTPS, net.js's dohAnswer).
//
//   const sw = StrataSwitch.create({ token, idleMs, keepMs, pps, bps, dns, log })
//     dns(query: Uint8Array) -> Promise<Uint8Array | null>   (optional)
//     log(text)                                               (optional)
//   const m = sw.connect({ send(bytes), kind: "udp" | "ws" | "port", local, from, key })
//     send: delivers one message (an IPv4 packet or a control message) to the member
//     key: a UDP member's address ("127.0.0.1:5000"): the same key is the same member
//   m.message(bytes)     a message from the member
//   m.close(why)         it is gone (a WebSocket closed, a tab left)
//   sw.tick(now)         now and then: silent UDP members leave, kept names expire
//   sw.members(room)     [{ n, name }] of a room, by number
//   sw.onchange(fn)      fn(room) after a room's members changed
//   sw.count()           members in all rooms
"use strict";
(function (root) {
  const HOSTS = 60, SELF = 62, NET = 0x0a000000, MTU = 1500, NAME = 32, ROOM = 64, INFO_PORT = 8766;

  const be16 = (p, o) => (p[o] << 8) | p[o + 1];
  const be32 = (p, o) => ((p[o] << 24) | (p[o + 1] << 16) | (p[o + 2] << 8) | p[o + 3]) >>> 0;
  const put16 = (p, o, v) => { p[o] = (v >>> 8) & 255; p[o + 1] = v & 255; };
  const put32 = (p, o, v) => { p[o] = (v >>> 24) & 255; p[o + 1] = (v >>> 16) & 255; p[o + 2] = (v >>> 8) & 255; p[o + 3] = v & 255; };
  function sum(p, o, n, s) {
    for (let i = 0; i + 1 < n; i += 2) s += (p[o + i] << 8) | p[o + i + 1];
    if (n & 1) s += p[o + n - 1] << 8;
    return s;
  }
  function fold(s) { while (s > 0xffff) s = (s & 0xffff) + Math.floor(s / 65536); return ~s & 0xffff; }
  const addrOf = (n) => (NET | n) >>> 0;
  const textOf = (s) => new TextEncoder().encode(s);

  // lower case, letters, digits and '-' only
  function clean(bytes, max) {
    let s = "";
    for (const b of bytes) {
      if (s.length >= max) break;
      let c = String.fromCharCode(b);
      if (c >= "A" && c <= "Z") c = c.toLowerCase();
      if ((c >= "a" && c <= "z") || (c >= "0" && c <= "9") || c === "-") s += c;
    }
    return s;
  }

  function create(opts = {}) {
    const o = Object.assign({ token: null, idleMs: 60000, keepMs: 600000, pps: 20000, bps: 50e6, dns: null, log: null }, opts);
    const mem = new Set();          // members (joined or not)
    const byKey = new Map();        // UDP members by their address
    const kept = [];                // {room, name, n, until}
    let change = null;
    const now = () => Date.now();
    const log = (s) => { if (o.log) o.log("strata-switch: " + s); };
    const who = (m) => m.room ? `${m.name} (10.0.0.${m.n}, room ${m.room})` : `${m.name} (10.0.0.${m.n})`;

    const joined = (room) => [...mem].filter((m) => m.joined && m.room === room);
    const at = (room, n) => joined(room).find((m) => m.n === n) || null;
    const named = (room, name) => joined(room).find((m) => m.name === name) || null;
    const keptNamed = (room, name) => kept.find((k) => k.room === room && k.name === name) || null;
    const keptNumber = (room, n) => kept.some((k) => k.room === room && k.n === n);

    function deliver(to, p) {
      if (to.gone) return;
      try { to.send(p); to.out++; } catch (e) { to.drop++; }
    }
    function sendText(m, kind, s) {
      const t = textOf(s).subarray(0, 250), b = new Uint8Array(2 + t.length);
      b[0] = 0; b[1] = kind.charCodeAt(0); b.set(t, 2);
      deliver(m, b);
    }
    function announce(room) {
      const list = joined(room).sort((a, b) => a.n - b.n), parts = [0, 77, list.length];
      for (const m of list) { const t = textOf(m.name); parts.push(m.n, t.length, ...t); }
      const b = Uint8Array.from(parts);
      for (const m of list) deliver(m, b);
      if (change) change(room);
    }
    function counters(m, what) {
      log(`${who(m)} ${what}: ${m.in} in, ${m.out} out, ${m.drop} dropped, ${m.spoof} spoofed, 0 through the uplink`);
    }
    function leave(m, why) {
      if (m.gone) return;
      m.gone = true;
      mem.delete(m);
      if (m.key) byKey.delete(m.key);
      if (!m.joined) return;
      counters(m, why);
      let k = keptNamed(m.room, m.name);
      if (!k) { k = { room: m.room, name: m.name }; kept.push(k); }
      k.n = m.n; k.until = now() + o.keepMs;
      announce(m.room);
    }
    function welcome(m) {
      const t = textOf(m.name), b = new Uint8Array(5 + t.length);
      b[0] = 0; b[1] = 65; b[2] = 1; b[3] = m.n; b[4] = t.length; b.set(t, 5);
      deliver(m, b);
    }
    function taken(room, name, me) {
      if (name === "self" || name === "switch" || name === "lan") return true;
      const x = named(room, name);
      return !!x && x !== me;
    }
    function refuse(m, text) { sendText(m, "E", text); leave(m, "refused"); }

    function hello(m, d) {
      if (m.joined) { welcome(m); return; }                // (again: the welcome was lost)
      if (d.length < 4 || d[2] !== 1) return refuse(m, "this switch speaks version 1");
      const want = d[3], f = [];
      let off = 4;
      for (let i = 0; i < 3; i++) {
        if (off >= d.length || off + 1 + d[off] > d.length) return refuse(m, "a malformed hello");
        f.push(d.subarray(off + 1, off + 1 + d[off]));
        off += 1 + d[off];
      }
      if (o.token != null && new TextDecoder().decode(f[2]) !== o.token) return refuse(m, "a wrong token");
      m.room = clean(f[0], ROOM);
      let name = clean(f[1], NAME);
      if (joined(m.room).length >= HOSTS) return refuse(m, "the room is full");
      if (name && want) {                                  // the same machine started again
        const x = named(m.room, name);
        if (x && x !== m && x.n === want && ((x.kind === "udp" && m.kind === "udp" && x.from === m.from) || (x.local && m.local)))
          leave(x, "was replaced (the machine started again)");
      }
      if (name && taken(m.room, name, m)) {
        const base = name;
        for (let k = 2; ; k++) {
          const suf = "-" + k;
          name = base.slice(0, NAME - suf.length) + suf;
          if (!taken(m.room, name, m)) break;
        }
      }
      let num = 0;
      if (want >= 1 && want <= HOSTS && !at(m.room, want)) num = want;
      const k = name ? keptNamed(m.room, name) : null;
      if (!num && k && !at(m.room, k.n)) num = k.n;
      for (let pass = 0; pass < 2 && !num; pass++)
        for (let i = 1; i <= HOSTS && !num; i++) if (!at(m.room, i) && (pass || !keptNumber(m.room, i))) num = i;
      if (!num) return refuse(m, "the room is full");
      for (let i = kept.length - 1; i >= 0; i--)
        if (kept[i].room === m.room && (kept[i] === k || kept[i].n === num)) kept.splice(i, 1);
      if (!name) { name = "m" + num; for (let j = 2; taken(m.room, name, m); j++) name = `m${num}-${j}`; }
      m.name = name; m.n = num; m.joined = true;
      m.tp = o.pps; m.tb = o.bps; m.tms = now();
      log(`${who(m)} joined over ${m.kind === "udp" ? "udp " + m.from : m.kind === "ws" ? "a WebSocket" : "the page"}`);
      welcome(m);
      announce(m.room);
    }

    function ipHead(r, src, dst, pr, t) {
      r[0] = 0x45; r[1] = 0; put16(r, 2, t); r[4] = r[5] = 0; r[6] = 0x40; r[7] = 0; r[8] = 64; r[9] = pr; r[10] = r[11] = 0;
      put32(r, 12, src); put32(r, 16, dst);
      put16(r, 10, fold(sum(r, 0, 20, 0)));
    }
    function refuseSyn(m, p, hl, tl) {
      const t = hl;
      if (tl < hl + 20 || !(p[t + 13] & 0x02) || (p[t + 13] & 0x14)) return;
      const r = new Uint8Array(40), s = 20, dl = tl - hl - (p[t + 12] >> 4) * 4;
      put16(r, s, be16(p, t + 2)); put16(r, s + 2, be16(p, t));
      put32(r, s + 8, (be32(p, t + 4) + 1 + dl) >>> 0);
      r[s + 12] = 5 << 4; r[s + 13] = 0x14;
      ipHead(r, be32(p, 16), be32(p, 12), 6, 40);
      put16(r, s + 16, fold(sum(r, s, 20, sum(r, 12, 8, 0) + 6 + 20)));
      deliver(m, r);
    }
    function echo(m, p, hl, tl) {
      if (p[9] !== 1 || tl < hl + 8 || p[hl] !== 8 || tl > MTU) return;
      const t = 20 + tl - hl, r = new Uint8Array(t);
      r.set(p.subarray(hl, tl), 20);
      r[20] = 0; r[22] = r[23] = 0;
      put16(r, 22, fold(sum(r, 20, t - 20, 0)));
      ipHead(r, be32(p, 16), be32(p, 12), 1, t);
      deliver(m, r);
    }
    // a DNS answer message (or the query with rcode) to the member, from the address it asked
    function dnsReply(m, p, hl, msg) {
      const w = msg.length, r = new Uint8Array(28 + w);
      r.set(msg, 28);
      put16(r, 20, be16(p, hl + 2)); put16(r, 22, be16(p, hl)); put16(r, 24, w + 8); put16(r, 26, 0);
      ipHead(r, be32(p, 16), be32(p, 12), 17, 28 + w);
      deliver(m, r);
    }
    // A DNS query to an address that is not a member: answered here (true), or not one.
    function dns(m, p, hl, tl) {
      const ul = be16(p, hl + 4);
      if (ul < 8 || hl + ul > tl) return true;
      const q = p.subarray(hl + 8, hl + ul), n = q.length;
      if (n < 17 || (q[2] & 0x80)) return true;
      let off = 12, name = "";
      while (off < n && q[off]) {
        const l = q[off++];
        if (l > 63 || off + l > n || name.length + l + 2 >= 256) return true;
        if (name) name += ".";
        for (let i = 0; i < l; i++) { const c = String.fromCharCode(q[off++]); name += c >= "A" && c <= "Z" ? c.toLowerCase() : c; }
      }
      if (off + 5 > n) return true;
      const qend = off + 5, qtype = be16(q, off + 1), lan = name.endsWith(".lan");
      if (lan) name = name.slice(0, -4);
      let a = 0;
      if (!name.includes(".")) {
        if (name === "self") a = addrOf(m.n);
        else if (name === "switch") a = addrOf(SELF);
        else { const t = named(m.room, name); if (t) a = addrOf(t.n); }
      }
      const rcode = a ? 0 : lan ? 3 : 5;
      if (rcode === 5 && o.dns && (be32(p, 16) & 0xffffff00) >>> 0 !== NET) { // a real name: the page asks for it
        const query = q.slice(), pk = p.slice(0, hl + 8);
        o.dns(query).then((ans) => {
          if (m.gone) return;
          if (ans && ans.length <= MTU - 28) dnsReply(m, pk, hl, ans);
          else { const r = query.slice(0, qend); r[2] = 0x80 | (query[2] & 1); r[3] = 0x80 | 2; r.fill(0, 6, 12); dnsReply(m, pk, hl, r); }
        }, () => {});
        return true;
      }
      if (qend > MTU - 28 - 16) return true;
      const r = new Uint8Array(qend + 16);
      r.set(q.subarray(0, qend));
      r[2] = 0x80 | 0x04 | (q[2] & 1); r[3] = 0x80 | rcode;
      put16(r, 4, 1); put16(r, 6, 0); put16(r, 8, 0); put16(r, 10, 0);
      let w = qend;
      if (a && (qtype === 1 || qtype === 255)) {
        r[w] = 0xc0; r[w + 1] = 12; put16(r, w + 2, 1); put16(r, w + 4, 1); put32(r, w + 6, 10); put16(r, w + 10, 4); put32(r, w + 12, a);
        w += 16;
        put16(r, 6, 1);
      }
      dnsReply(m, p, hl, r.subarray(0, w));
      return true;
    }

    // a UDP datagram to the switch's port: who the asker is ("self"), or its room
    function info(m, p, hl, tl) {
      const ul = be16(p, hl + 4);
      if (ul < 8 || hl + ul > tl) return;
      const self = ul - 8 >= 4 && String.fromCharCode(...p.subarray(hl + 8, hl + 12)) === "self";
      const text = self ? `${m.name}.lan 10.0.0.${m.n}\n`
        : joined(m.room).sort((a, b) => a.n - b.n).map((o) => `10.0.0.${o.n} ${o.name}.lan${o === m ? " (this machine)" : ""}\n`).join("");
      const d = textOf(text).subarray(0, MTU - 28), r = new Uint8Array(28 + d.length);
      r.set(d, 28);
      put16(r, 20, INFO_PORT); put16(r, 22, be16(p, hl)); put16(r, 24, d.length + 8); put16(r, 26, 0);
      ipHead(r, addrOf(SELF), be32(p, 12), 17, 28 + d.length);
      deliver(m, r);
    }

    function packet(m, p) {
      const t = now();
      const dt = (t - m.tms) / 1000;
      m.tms = t;
      m.tp = Math.min(o.pps, m.tp + dt * o.pps);
      m.tb = Math.min(o.bps, m.tb + dt * o.bps);
      if (m.tp < 1 || m.tb < p.length) { m.drop++; return; }
      m.tp -= 1; m.tb -= p.length;
      if (p.length < 20 || p[0] >> 4 !== 4) { m.drop++; return; }
      const hl = (p[0] & 15) * 4, tl = be16(p, 2);
      if (hl < 20 || tl < hl || tl > p.length) { m.drop++; return; }
      if (p.length > tl) p = p.subarray(0, tl);
      const src = be32(p, 12), dst = be32(p, 16);
      if (src !== addrOf(m.n)) { m.spoof++; return; }
      m.in++;
      if (((dst & 0xffffff00) >>> 0) === NET && (dst & 255) >= 1 && (dst & 255) <= HOSTS) {
        const to = at(m.room, dst & 255);
        if (to === m) return;
        if (to) { deliver(to, p); return; }
      }
      if (dst === ((NET | 255) >>> 0) || dst === 0xffffffff) {
        for (const x of joined(m.room)) if (x !== m) deliver(x, p);
        return;
      }
      if (dst === addrOf(SELF) && p[9] === 1) { echo(m, p, hl, tl); return; }
      if (dst === addrOf(SELF) && p[9] === 17 && tl >= hl + 8 && be16(p, hl + 2) === INFO_PORT) { info(m, p, hl, tl); return; }
      if (p[9] === 17 && tl >= hl + 8 && be16(p, hl + 2) === 53 && dns(m, p, hl, tl)) return;
      if (p[9] === 6) { refuseSyn(m, p, hl, tl); return; }
      m.drop++;
    }

    function message(m, d) {
      m.seen = now();
      if (!d.length || m.gone) return;
      if (d[0] === 0) {
        if (d.length < 2) return;
        if (d[1] === 72) hello(m, d);                      // H
        else if (d[1] === 75 && m.joined) deliver(m, Uint8Array.of(0, 75)); // K
        else if (d[1] === 66) leave(m, "left");            // B
        return;
      }
      if (!m.joined) return;
      if (d.length > MTU) { m.drop++; return; }
      packet(m, d);
    }

    return {
      connect(c) {
        if (c.key && byKey.has(c.key)) return byKey.get(c.key);
        const m = { send: c.send, kind: c.kind || "port", local: c.local !== false, from: c.from || "", key: c.key || null,
                    joined: false, gone: false, room: "", name: "", n: 0, seen: now(),
                    in: 0, out: 0, drop: 0, spoof: 0, tp: 0, tb: 0, tms: 0 };
        m.message = (d) => message(m, d);
        m.close = (why) => leave(m, why || "left");
        mem.add(m);
        if (m.key) byKey.set(m.key, m);
        return m;
      },
      byKey: (k) => byKey.get(k) || null,
      tick(t = now()) {
        for (const m of [...mem]) if (m.kind === "udp" && t - m.seen > o.idleMs) leave(m, "went silent");
        for (let i = kept.length - 1; i >= 0; i--) if (t > kept[i].until) kept.splice(i, 1);
      },
      members: (room = "") => joined(room).sort((a, b) => a.n - b.n).map((m) => ({ n: m.n, name: m.name })),
      count: () => [...mem].filter((m) => m.joined).length,
      onchange(fn) { change = fn; },
    };
  }

  const api = { create };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  else root.StrataSwitch = api;
})(typeof self !== "undefined" ? self : this);
