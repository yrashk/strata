// The play page's LAN (doc/lan-proposal.md, step 4): its machines join a
// switch (the protocol: tools/strata-switch.c's header) in one of three ways,
// and become 10.0.0.n, NAME.lan.
//
//   "page"    a switch (switch.js) in this page: its machines only. Names that
//             are not the LAN's are asked of DNS over HTTPS (net.js).
//   "tab"     one switch for this page in all of this browser's tabs: the tab
//             that holds the Web Lock "strata-lan-switch" runs it, the others
//             reach it through BroadcastChannel("strata-lan"). When that tab
//             closes, another takes the lock and a new switch; every machine
//             says its hello again, asking for the number it had.
//   "switch"  a WebSocket to a switch the user names (tools/strata-switch.c on
//             this computer: ws://127.0.0.1:8766/, so the page's machines and
//             the desktop's are one LAN; or one elsewhere), with a room and a
//             token if it wants one.
//
//   StrataLan.join(mode, {url, room, token}, {name, want, key}) -> Promise<member>
//     (member: net.js's join: n, name, send(pkt), close(), on.packet, on.members)
//   StrataLan.reset()     the page's own switch is dropped (a new run)
//   StrataLan.leader()    this tab runs the tabs' switch
"use strict";
const StrataLan = (() => {
  const dns = (q) => StrataNet.dohAnswer(q, self.fetch.bind(self));
  let pageSw = null;

  // ---- the tabs' switch
  const tab = { id: Math.random().toString(36).slice(2), bc: null, leader: false, sw: null, local: new Map(), ready: null };
  let readyNow = null;
  function toSwitch(key, data) {
    let m = tab.sw.byKey(key);
    if (!m) m = tab.sw.connect({ kind: "port", key, local: true, send: (b) => fromSwitch(key, b) });
    m.message(data);
  }
  function fromSwitch(key, b) {
    const l = tab.local.get(key);
    if (l) { if (l.onmessage) l.onmessage(b); }
    else tab.bc.postMessage({ t: "pkt", to: key, data: b });
  }
  // a new switch: say every joined machine's hello again, asking for its number
  function rehello() {
    for (const l of tab.local.values()) if (l.hello && l.n) { const h = l.hello.slice(); h[3] = l.n; l.send(h); }
  }
  function becomeLeader() {
    tab.leader = true;
    tab.sw = StrataSwitch.create({ dns });
    tab.bc.postMessage({ t: "leader", id: tab.id });
    rehello();
    if (readyNow) readyNow();
  }
  function tabInit() {
    if (tab.ready) return tab.ready;
    tab.bc = new BroadcastChannel("strata-lan");
    tab.ready = new Promise((res) => { readyNow = res; });
    tab.bc.onmessage = (e) => {
      const m = e.data;
      if (!m) return;
      if (m.t === "pkt" && m.to === "switch") { if (tab.leader) toSwitch(m.from, new Uint8Array(m.data)); }
      else if (m.t === "pkt") { const l = tab.local.get(m.to); if (l && l.onmessage) l.onmessage(new Uint8Array(m.data)); }
      else if (m.t === "who") { if (tab.leader) tab.bc.postMessage({ t: "leader", id: tab.id }); }
      else if (m.t === "leader" && m.id !== tab.id) { rehello(); if (readyNow) readyNow(); }
    };
    if (navigator.locks && navigator.locks.request)   // held until this tab closes: then the next tab gets it
      navigator.locks.request("strata-lan-switch", () => { becomeLeader(); return new Promise(() => {}); });
    tab.bc.postMessage({ t: "who" });
    setTimeout(() => {
      if (!navigator.locks && !tab.leader) becomeLeader(); // (no Web Locks: nobody answered, so this tab runs it)
      if (readyNow) readyNow();
    }, 400);
    addEventListener("pagehide", () => { for (const l of tab.local.values()) try { l.send(Uint8Array.of(0, 66)); } catch (e) { /* gone */ } });
    return tab.ready;
  }
  function tabTransport(key) {
    key = tab.id + "/" + key;
    const l = { onmessage: null, onclose: null, hello: null, n: 0 };
    l.send = (b) => {
      if (b[0] === 0 && b[1] === 72) l.hello = b.slice();
      if (tab.leader) toSwitch(key, b);
      else tab.bc.postMessage({ t: "pkt", to: "switch", from: key, data: b });
    };
    l.close = () => tab.local.delete(key);
    tab.local.set(key, l);
    return l;
  }

  async function join(mode, opts, who) {
    let tr;
    if (mode === "page") {
      if (!pageSw) pageSw = StrataSwitch.create({ dns });
      tr = StrataNet.portTransport(pageSw);
    } else if (mode === "tab") {
      await tabInit();
      tr = tabTransport(who.key);
    } else tr = await StrataNet.wsTransport(opts.url);
    const me = await StrataNet.join(tr, { name: who.name, want: who.want || 0, room: opts.room || "", token: opts.token || "" });
    tr.n = me.n;
    return me;
  }
  return { join, reset() { pageSw = null; }, leader: () => tab.leader };
})();
