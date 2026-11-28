// The play page's network (common/net.h's browser modes), shared by the
// worker (worker.js: importScripts) and the node tests (tools/wasm-run.js:
// require). Nothing here talks to a server the user did not choose, except
// the two public DNS-over-HTTPS services that answer the guest's DNS queries
// in "peer" mode.
//
//   StrataNet.dohAnswer(query, fetchFn) -> Promise<Uint8Array | null>
//     query: a DNS query message (what the guest sent to port 53). Asks
//     Cloudflare's JSON API (https://cloudflare-dns.com/dns-query), then
//     Google's (https://dns.google/resolve) if that fails, and builds the DNS
//     answer message from the JSON: A and CNAME records, the response code.
//     null if neither answered (the guest's resolver then times out).
//   StrataNet.link(M, hop, post, {url}) -> {stop()}
//     the "relay" mode: packets the guest sends (Module.webNetTx) go to a
//     WebSocket (tools/netrelay); what arrives goes to the guest (web_net_rx).
//   StrataNet.join(transport, who) -> Promise<{n, name, send(pkt), close(), on}>
//     a machine joins a switch's LAN (tools/strata-switch.c, switch.js: the
//     protocol is in strata-switch.c's header) through a transport: says the
//     hello (who: {name, room, token, want}), waits for the welcome (n: the
//     host number, so the machine is 10.0.0.n; name: the one given), then
//     passes packets both ways. on.packet(pkt), on.members([{n, name}]),
//     on.error(text), on.closed(), on.welcome(me) (joined again, to a new
//     switch: n and name may have changed) are the caller's to set.
//     A transport: {send(bytes), close(), onmessage: fn(bytes), onclose: fn()}.
//   StrataNet.wsTransport(url) -> Promise<transport>   a WebSocket to a switch
//   StrataNet.portTransport(member) -> transport        a member of a switch.js
//     in the same JavaScript (the page's own switch)
"use strict";
(function (root) {
  const DOH = [
    (name) => `https://cloudflare-dns.com/dns-query?name=${encodeURIComponent(name)}&type=A`,
    (name) => `https://dns.google/resolve?name=${encodeURIComponent(name)}&type=A`,
  ];

  // the question's name and type, and where the question ends
  function question(q) {
    if (q.length < 17) return null;
    let o = 12, parts = [];
    while (o < q.length && q[o]) {
      const l = q[o++];
      if (l > 63 || o + l > q.length) return null;
      parts.push(String.fromCharCode(...q.subarray(o, o + l)));
      o += l;
    }
    if (o + 5 > q.length) return null;
    return { name: parts.join("."), type: (q[o + 1] << 8) | q[o + 2], end: o + 5 };
  }

  function encName(name) {
    const out = [];
    for (const label of name.replace(/\.$/, "").split(".")) {
      if (!label) continue;
      const b = Array.from(label, (c) => c.charCodeAt(0) & 255).slice(0, 63);
      out.push(b.length, ...b);
    }
    out.push(0);
    return out;
  }

  // the DNS answer to query q from the JSON reply j
  function build(q, qi, j) {
    const out = Array.from(q.subarray(0, qi.end));
    out[2] = 0x80 | (q[2] & 1);                          // a response, RD as asked
    out[3] = 0x80 | ((j.Status | 0) & 15);               // RA, the response code
    out[6] = out[7] = out[8] = out[9] = out[10] = out[11] = 0;
    let an = 0;
    for (const a of j.Answer || []) {
      const ttl = Math.max(0, Math.min(a.TTL | 0, 0x7fffffff));
      let rd;
      if (a.type === 1) {
        const p = String(a.data).split(".").map((x) => x | 0);
        if (p.length !== 4) continue;
        rd = p;
      } else if (a.type === 5) rd = encName(String(a.data));
      else continue;
      out.push(...encName(String(a.name)), 0, a.type, 0, 1, ttl >>> 24, (ttl >> 16) & 255, (ttl >> 8) & 255, ttl & 255,
               rd.length >> 8, rd.length & 255, ...rd);
      an++;
    }
    out[6] = an >> 8;
    out[7] = an & 255;
    return new Uint8Array(out);
  }

  async function dohAnswer(query, fetchFn) {
    const q = new Uint8Array(query);
    const qi = question(q);
    if (!qi) return null;
    for (const url of DOH) {
      try {
        const r = await fetchFn(url(qi.name), { headers: { accept: "application/dns-json" } });
        if (!r.ok) continue;
        return build(q, qi, await r.json());
      } catch (e) { /* the next one */ }
    }
    return null;
  }

  // The guest's DNS queries in "peer" mode: answered over HTTPS.
  function peer(M, hop, fetchFn) {
    const buf = M._malloc(1500);
    M.webDns = (ptr, n) => {
      const q = M.HEAPU8.slice(ptr, ptr + n);
      dohAnswer(q, fetchFn).then((r) => {
        if (!r || r.length > 1472) return;
        M.HEAPU8.set(r, buf);
        M._web_net_dns(buf, r.length);
        hop();
      });
    };
  }

  // ---- a member of a switch's LAN
  function hello(who) {
    const enc = (s) => { const b = new TextEncoder().encode(s || ""); return [b.length > 60 ? 60 : b.length, ...b.subarray(0, 60)]; };
    return Uint8Array.from([0, 72, 1, who.want | 0, ...enc(who.room), ...enc(who.name), ...enc(who.token)]);
  }
  function members(d) {
    const out = [];
    let o = 3;
    for (let i = 0; i < d[2] && o + 1 < d.length; i++) {
      const l = d[o + 1];
      out.push({ n: d[o], name: new TextDecoder().decode(d.subarray(o + 2, o + 2 + l)) });
      o += 2 + l;
    }
    return out;
  }
  function join(tr, who) {
    return new Promise((resolve, reject) => {
      const on = { packet: null, members: null, error: null, closed: null, welcome: null };
      let me = null, done = false, keep = 0, last = [];
      const timer = setTimeout(() => { if (!done) { done = true; reject(new Error("the switch did not answer")); } }, 8000);
      const close = () => {
        clearInterval(keep);
        try { tr.send(Uint8Array.of(0, 66)); } catch (e) { /* gone */ }  // bye
        try { tr.close(); } catch (e) { /* gone */ }
      };
      tr.onmessage = (d) => {
        if (!d.length) return;
        if (d[0] !== 0) { if (me && on.packet) on.packet(d); return; }
        if (d[1] === 65 && d.length >= 5 && me) {               // A again: joined again (a new switch)
          me.n = d[3];
          me.name = new TextDecoder().decode(d.subarray(5, 5 + d[4]));
          if (on.welcome) on.welcome(me);
        } else if (d[1] === 65 && d.length >= 5) {              // A: the welcome
          me = { n: d[3], name: new TextDecoder().decode(d.subarray(5, 5 + d[4])), on, close,
                 send: (p) => tr.send(p), members: () => last };
          keep = setInterval(() => { try { tr.send(Uint8Array.of(0, 75)); } catch (e) { /* gone */ } }, 15000);
          done = true; clearTimeout(timer); resolve(me);
        } else if (d[1] === 77) {                                // M: the members
          last = members(d);
          if (on.members) on.members(last);
        } else if (d[1] === 69) {                                // E: refused
          const text = new TextDecoder().decode(d.subarray(2));
          if (!done) { done = true; clearTimeout(timer); reject(new Error(text)); }
          else if (on.error) on.error(text);
        }
      };
      tr.onclose = () => {
        clearInterval(keep);
        if (!done) { done = true; clearTimeout(timer); reject(new Error("the switch closed the connection")); }
        else if (on.closed) on.closed();
      };
      tr.send(hello(who));
    });
  }
  function wsTransport(url) {
    return new Promise((resolve, reject) => {
      let ws;
      try { ws = new WebSocket(url); } catch (e) { reject(e); return; }
      ws.binaryType = "arraybuffer";
      const tr = { onmessage: null, onclose: null, send: (b) => { if (ws.readyState === 1) ws.send(b); }, close: () => ws.close() };
      ws.onopen = () => resolve(tr);
      ws.onerror = () => reject(new Error(`cannot reach ${url}`));
      ws.onmessage = (e) => { if (tr.onmessage) tr.onmessage(new Uint8Array(e.data)); };
      ws.onclose = () => { if (tr.onclose) tr.onclose(); };
    });
  }
  // sw: a switch.js switch in this JavaScript; the member is made here
  function portTransport(sw) {
    const tr = { onmessage: null, onclose: null };
    const m = sw.connect({ kind: "port", local: true, send: (b) => { if (tr.onmessage) tr.onmessage(b); } });
    tr.send = (b) => m.message(b);
    tr.close = () => m.close("left");
    return tr;
  }
  // The guest's side of a member: what it sends goes to the switch, what comes goes to it.
  function attach(M, hop, me) {
    const buf = M._malloc(1500);
    M._web_net_hint(me.n);
    M.webNetTx = (ptr, n) => me.send(M.HEAPU8.slice(ptr, ptr + n));
    me.on.packet = (p) => {
      if (!p.length || p.length > 1500) return;
      M.HEAPU8.set(p, buf);
      M._web_net_rx(buf, p.length);
      hop();
    };
  }

  // "relay": a WebSocket to opts.url.
  // post(text): a note for the page (the address this tab took, the relay's state).
  function link(M, hop, post, opts) {
    const buf = M._malloc(1500);
    const rx = (data) => {
      const p = new Uint8Array(data);
      if (!p.length || p.length > 1500) return;
      M.HEAPU8.set(p, buf);
      M._web_net_rx(buf, p.length);
      hop();
    };
    let ws;
    try { ws = new WebSocket(opts.url); } catch (e) { post(`relay: ${e.message || e}`); return { stop() {} }; }
    ws.binaryType = "arraybuffer";
    ws.onopen = () => post(`relay: connected to ${opts.url}; every packet of this machine goes through it`);
    ws.onclose = () => post(`relay: ${opts.url} closed the connection`);
    ws.onerror = () => post(`relay: cannot reach ${opts.url}`);
    ws.onmessage = (e) => rx(e.data);
    M.webNetTx = (ptr, n) => { if (ws.readyState === 1) ws.send(M.HEAPU8.slice(ptr, ptr + n)); };
    return { stop() { try { ws.close(); } catch (e) { /* gone */ } } };
  }

  const api = { dohAnswer, peer, link, question, build, join, wsTransport, portTransport, attach, hello };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  else root.StrataNet = api;
})(typeof self !== "undefined" ? self : this);
