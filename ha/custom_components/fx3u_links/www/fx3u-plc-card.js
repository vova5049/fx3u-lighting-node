// fx3u-plc-card: one PLC at a glance — header in the station colour, state chips, and the links table
// rows that touch this station, with live virtual bits and zone states. Tap a zone chip = toggle it.
// Config: { type: custom:fx3u-plc-card, station: plc1, label: "Stacja 1", color: "#1e88e5", part: header|links }
const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
const TYPE = { single: "pojedyncze", double: "podwójne", triple: "potrójne", long: "długie" };
const ACT = { follow: "śledzi", toggle: "przełącza", on: "włącza", off: "wyłącza", group: "grupa" };
const WCMD = { toggle: "przełącz", on: "włącz", off: "wyłącz", preset: "preset", effect: "efekt", cycle: "kolejny preset" };
const WPRESS = { short: "krótkie", long: "długie", double: "podwójne" };
// D621 of the table interpreter: 3 = header and sum OK (PLC uses the table), else fallback 1:1
const TBL = (v) => v === "3" ? ["tabela działa", "ok", "PLC wykonuje tabelę powiązań (D621 = 3)"]
  : v === "unknown" || v === "unavailable" || v === "-1" ? ["tabela: brak danych", "warn", "Węzeł nie odczytał D621"]
  : ["awaryjnie 1:1", "bad", `D621 = ${v}: nagłówek albo suma tabeli niezgodne, PLC działa 1:1`];
const oct = (n) => n.toString(8);
const zid = (st, z) => `light.fx3u_${st}_z${String(z).padStart(2, "0")}`;

// STAT line of the node log sensor: key=value pairs. Label, and a test that marks a wrong value.
const STAT = [
  ["build", "Firmware", null], ["station", "Stacja", null], ["base_mac", "MAC", null],
  ["link", "Łącze PLC", (v) => v !== "ok"], ["baud", "Prędkość portu", (v) => v !== "115200"],
  ["mqtt", "MQTT", (v) => v !== "1"], ["wifi", "Wi-Fi", (v) => v !== "set"], ["ntp", "Czas NTP", (v) => v !== "1"],
  ["pins", "Piny UART", (v) => v !== "OK"], ["write_enable", "Kompilacja z zapisem", (v) => v !== "0"],
  ["service", "Tryb serwisowy", (v) => v !== "0"], ["bridge", "Przekazywanie MINI-DIN", null],
  ["foreign", "Obcy nadawca", (v) => v !== "0"], ["resp_bytes", "Bajty odpowiedzi PLC", null],
  ["release", "Nowe wydanie", null],  // "fw" is cut by the 255-char state limit
];
const YESNO = { mqtt: 1, ntp: 1, service: 1, bridge: 1, write_enable: 1 };

class Fx3uPlcCard extends HTMLElement {
  setConfig(c) {
    if (!c.station && c.part !== "map") throw new Error("station required");
    this.c = { label: "", color: "#1e88e5", part: "header", ...c };
    this.attachShadow({ mode: "open" });
    this.rows = null;
  }
  getCardSize() { return this.c.part === "header" ? 2 : 4; }
  getGridOptions() { return { columns: 12, rows: "auto" }; }
  set hass(h) {
    this._h = h;
    if (this.c.part === "links" && this.rows === null) this.load();
    this.render();
  }
  async load() {
    this.rows = [];
    this.plc = this.plc || [];
    this.wled = this.wled || [];
    this.wdev = this.wdev || {};
    try {
      const r = await this._h.callWS({ type: "fx3u_links/get" });
      this.rows = r.links || [];
      this.plc = (r.plc || {})[this.c.station] || [];
      this.wled = r.wled || [];
      this.wdev = r.wdev || {};
      this.ver = r.ver;
    } catch (e) { this.err = "Brak dostępu do tabeli powiązań (wymaga konta administratora)."; }
    this.render();
    clearTimeout(this.t);
    this.t = setTimeout(() => { this.rows = null; if (this._h) this.hass = this._h; }, 30000);
  }
  st(id) { const s = this._h && this._h.states[id]; return s ? s.state : "unavailable"; }
  chip(text, cls, title) { return `<span class="chip ${cls}" title="${esc(title || "")}">${esc(text)}</span>`; }
  header() {
    const s = this.c.station, run = this.st(`binary_sensor.fx3u_${s}_run`), link = this.st(`sensor.fx3u_${s}_link`);
    let on = 0, avail = 0;
    for (let z = 0; z < 24; z++) { const v = this.st(zid(s, z)); if (v === "on") on++; if (v !== "unavailable") avail++; }
    const runC = run === "on" ? this.chip("RUN", "ok") : this.chip(run === "off" ? "STOP" : "brak danych", "bad");
    const linkC = this.chip(`łącze: ${link}`, link === "ok" ? "ok" : "warn");
    const [tt, tc, th] = TBL(this.st(`sensor.fx3u_${s}_tbl_pst`));
    const tC = this.chip(tt, tc, th);
    const zC = avail ? this.chip(`świeci ${on} z 24`, on ? "lit" : "") : this.chip("strefy niedostępne", "bad", "Stan Y starszy niż 5 s albo tryb serwisowy");
    return `<div class="head"><div class="badge">${esc(s.toUpperCase())}</div>
      <div class="ttl"><div class="name">${esc(this.c.label)}</div><div class="sub">węzeł ${esc(s)}</div></div>
      <div class="chips">${runC}${linkC}${tC}${zC}</div></div>`;
  }
  map() {
    // nodes: configured stations + every station any node hears; edge = one direction heard (rssi, age)
    const cfg = this.c.stations || [], names = new Set(cfg.map((x) => x.station)), edges = [];
    for (const x of cfg) {
      const e = this._h.states[`sensor.fx3u_${x.station}_nb`];
      for (const n of (e && e.attributes.nb) || []) { // numbers forced, names escaped later
        names.add(String(n.st)); edges.push({ a: String(n.st), b: x.station, rssi: Number(n.rssi) | 0, min: Number(n.min) | 0,
          max: Number(n.max) | 0, age_s: Number(n.age_s) | 0, n: Number(n.n) | 0 }); }
    }
    const list = [...names], R = 110, W = 340, H = 300, cx = W / 2, cy = H / 2 + 5;
    const pos = {}; list.forEach((n, i) => { const t = -Math.PI / 2 + (2 * Math.PI * i) / list.length;
      pos[n] = list.length === 1 ? [cx, cy] : [cx + R * Math.cos(t), cy + R * Math.sin(t)]; });
    const col = (r, age) => age > 10 ? "#9e9e9e" : r >= -65 ? "#43a047" : r >= -80 ? "#fb8c00" : "#e53935";
    const colorOf = (n) => esc((cfg.find((x) => x.station === n) || {}).color || "#9e9e9e");
    let svg = "";
    for (const e of edges) {
      const [x1, y1] = pos[e.a], [x2, y2] = pos[e.b], dx = x2 - x1, dy = y2 - y1, L = Math.hypot(dx, dy) || 1;
      const ox = (-dy / L) * 7, oy = (dx / L) * 7, c = col(e.rssi, e.age_s);  // two directions side by side
      svg += `<line x1="${x1 + ox}" y1="${y1 + oy}" x2="${x2 + ox}" y2="${y2 + oy}" stroke="${c}" stroke-width="4" stroke-linecap="round">
        <title>${esc(e.a)} → ${esc(e.b)}: ${e.rssi} dBm (min ${e.min}, max ${e.max}), ${e.age_s} s temu, ${e.n} ramek</title></line>`;
      const mx = (x1 + x2) / 2 + ox * 2.6, my = (y1 + y2) / 2 + oy * 2.6;
      svg += `<text x="${mx}" y="${my}" class="lbl" fill="${c}">${e.rssi} dBm</text>`;
    }
    for (const n of list) {
      const [x, y] = pos[n], seen = cfg.some((c) => c.station === n);
      svg += `<circle cx="${x}" cy="${y}" r="26" fill="${colorOf(n)}" ${seen ? "" : 'stroke-dasharray="4 3" stroke="#9e9e9e" stroke-width="2" fill-opacity=".3"'}/>
        <text x="${x}" y="${y + 5}" class="node">${esc(n.toUpperCase())}</text>`;
    }
    const rows = edges.map((e) => `<div class="k">${esc(e.a.toUpperCase())} → ${esc(e.b.toUpperCase())}</div>
      <div class="v" style="color:${col(e.rssi, e.age_s)}">${e.rssi} dBm · ${e.age_s} s · ${e.n} ramek</div>`).join("");
    return `<div class="head"><div class="name">Mapa ESP-NOW</div></div>
      <svg viewBox="0 0 ${W} ${H}" style="width:100%;max-height:340px">${svg}</svg>
      <div class="legend"><span style="color:#43a047">● ≥ −65 dBm dobry</span><span style="color:#fb8c00">● −65…−80 słaby</span>
      <span style="color:#e53935">● &lt; −80 zły</span><span style="color:#9e9e9e">● brak ramek &gt; 10 s</span></div>
      <div class="grid">${rows || '<div class="empty">Brak danych o sąsiadach.</div>'}</div>`;
  }
  node() {
    const raw = this.st(`sensor.fx3u_${this.c.station}_log`);
    const kv = {};
    for (const m of raw.matchAll(/([a-z_]+)=(\S+)/g)) kv[m[1]] = m[2];
    if (!kv.build) return `<div class="empty">Brak raportu STAT węzła (przychodzi co ok. 60 s).</div>`;
    let h = `<div class="grid">`;
    for (const [k, label, bad] of STAT) {
      if (!(k in kv)) continue;
      let v = kv[k];
      if (YESNO[k]) v = v === "1" ? "tak" : v === "0" ? "nie" : v;
      const cls = bad ? (bad(kv[k]) ? "bad" : "ok") : "";
      h += `<div class="k">${esc(label)}</div><div class="v ${cls}">${esc(v)}</div>`;
    }
    return h + `</div><details><summary>Pełny raport</summary><code>${esc(raw)}</code></details>`;
  }
  zchip(st, z, act, ref) {
    const id = zid(st, z), v = this.st(id), cls = v === "on" ? "lit" : v === "unavailable" ? "bad" : "";
    const nm = st === this.c.station && this.c.names ? this.c.names[String(z)] : null;
    const label = `${st === this.c.station ? "" : st.toUpperCase() + " · "}Y${oct(z)}${nm ? " " + nm : ""}`;
    return `<button class="chip zone ${cls}" data-e="${esc(id)}" title="Strefa ${z} (${esc(v)}). Kliknij: włącz/wyłącz.">
      ${esc(label)}${ref ? " ★" : ""}<small>${esc(act || "")}</small></button>`;
  }
  vdot(t, i) {
    const vid = `switch.fx3u_${this.c.station}_${t}_x${oct(+i)}`, bit = this.st(vid);
    return `<button class="dot ${bit === "on" ? "on" : bit === "off" ? "" : "na"}" data-v="${esc(vid)}"
      title="Lampka wirtualna: ${esc(bit)}. Kliknij = jak kliknięcie przycisku."></button>`;
  }
  wchip(dev, text) {
    const d = this.wdev[dev] || {}, on = d.online;
    return `<span class="chip ${on ? "wled" : "bad"}" title="WLED ${esc(dev)}: ${on ? "online" : "offline"}">
      ✦ ${esc(d.name || dev)}<small>${esc(text)}</small></span>`;
  }
  links() {
    if (this.err) return `<div class="empty">${esc(this.err)}</div>`;
    if (this.rows === null) return `<div class="empty">Ładowanie…</div>`;
    const s = this.c.station, key = (t, i) => `${i}|${t}`, by = {};
    const add = (t, i, html) => ((by[key(t, i)] = by[key(t, i)] || []).push(html));
    for (const r of this.plc) {
      const act = r.action === "group" ? "grupa" : ACT[r.action];
      add(r.type, r.in, r.zones.map((z) => this.zchip(s, z, act, r.action === "group" && z === r.ref)).join(""));
    }
    for (const r of this.rows) if (r.src === s) add(r.type, r.in, this.zchip(r.dst, r.zone, ACT[r.action]));
    for (const r of this.wled) if (r.dir === "to" && r.src === s)
      add(r.type, r.in, this.wchip(r.dev, WCMD[r.cmd] + (r.cmd === "cycle" ? ` ${r.from || 1}–${r.val}` :
        ["preset", "effect"].includes(r.cmd) ? ` ${r.val}` : "")));
    const keys = Object.keys(by).sort((a, b) => {
      const [ia, ta] = a.split("|"), [ib, tb] = b.split("|");
      return +ia - +ib || Object.keys(TYPE).indexOf(ta) - Object.keys(TYPE).indexOf(tb);
    });
    let h = "", last = -1;
    for (const k of keys) {
      const [i, t] = k.split("|");
      h += `<div class="row ${+i === last ? "cont" : ""}">${this.vdot(t, i)}
        <span class="src">${+i === last ? "" : "X" + oct(+i)} <small>${esc(TYPE[t])}</small></span><span class="arrow">→</span>
        <span class="tgts">${by[k].join("")}</span></div>`;
      last = +i;
    }
    const foreign = this.rows.filter((r) => r.dst === s && r.src !== s);
    if (foreign.length) {
      h += `<div class="sec">Sterowane z innych PLC</div>`;
      for (const r of foreign)
        h += `<div class="row"><span class="src">${esc(r.src.toUpperCase())} · X${oct(r.in)} <small>${esc(TYPE[r.type])}</small></span>
          <span class="arrow">→</span><span class="tgts">${this.zchip(r.dst, r.zone, ACT[r.action])}</span></div>`;
    }
    const wfrom = this.wled.filter((r) => r.dir === "from" && r.dst === s);
    if (wfrom.length) {
      h += `<div class="sec">Sterowane przyciskiem WLED</div>`;
      for (const r of wfrom)
        h += `<div class="row">${this.wchip(r.dev, `przycisk ${r.btn} · ${WPRESS[r.press]}`)}<span class="arrow">→</span>
          <span class="tgts">${this.zchip(s, r.zone, ACT[r.action])}</span></div>`;
    }
    if (!h) h = `<div class="empty">Ten PLC nie ma powiązań.</div>`;
    const [tt, tc] = TBL(this.st(`sensor.fx3u_${s}_tbl_pst`));
    return h + `<div class="foot">Tabela ver ${esc(this.ver)} · <span class="${tc === "ok" ? "okt" : "badt"}">${esc(tt)}</span>
      · ★ strefa odniesienia grupy · <a href="/fx3u-powiazania">edytuj powiązania</a></div>`;
  }
  render() {
    if (!this.shadowRoot || !this._h) return;
    const col = this.c.color;
    this.shadowRoot.innerHTML = `<style>
      ha-card{border-left:6px solid ${col};padding:12px 14px;overflow:hidden}
      .head{display:flex;align-items:center;gap:12px;flex-wrap:wrap}
      .badge{background:${col};color:#fff;font-weight:700;font-size:20px;border-radius:10px;padding:6px 12px;letter-spacing:.5px}
      .ttl{flex:1;min-width:120px}.name{font-size:18px;font-weight:600}.sub{opacity:.6;font-size:12px}
      .chips{display:flex;gap:6px;flex-wrap:wrap}
      .chip{display:inline-flex;align-items:center;gap:6px;border-radius:14px;padding:3px 10px;font-size:13px;
        background:var(--secondary-background-color);color:var(--primary-text-color);border:1px solid var(--divider-color)}
      .chip.ok{background:rgba(67,160,71,.15);border-color:#43a047}.chip.warn{background:rgba(251,140,0,.15);border-color:#fb8c00}
      .chip.bad{background:rgba(229,57,53,.15);border-color:#e53935}.chip.wled{background:rgba(156,39,176,.12);border-color:#9c27b0}
      .row.cont{border-top:1px dashed var(--divider-color)}.okt{color:#43a047}.badt{color:#e53935;font-weight:600}.chip.lit{background:rgba(255,193,7,.25);border-color:#ffb300}
      button.chip{cursor:pointer;font:inherit;font-size:13px}button.chip small{opacity:.65}
      .row{display:flex;align-items:center;gap:8px;padding:6px 0;border-top:1px solid var(--divider-color);flex-wrap:wrap}
      button.dot{border:none;padding:0;cursor:pointer}.dot{width:16px;height:16px;border-radius:50%;background:var(--disabled-text-color);flex:none}
      .dot.on{background:#ffb300;box-shadow:0 0 6px #ffb300}.dot.na{background:transparent;border:2px dashed #e53935;width:8px;height:8px}
      .src{font-weight:600;min-width:110px}.src small{font-weight:400;opacity:.65}.arrow{opacity:.5}
      .tgts{display:flex;gap:6px;flex-wrap:wrap}.sec{margin-top:10px;font-size:12px;opacity:.7;text-transform:uppercase}
      .grid{display:grid;grid-template-columns:auto 1fr;gap:4px 14px;font-size:14px}.k{opacity:.7}
      .v{font-family:var(--code-font-family,monospace);word-break:break-all}.v.ok{color:#43a047}.v.bad{color:#e53935;font-weight:600}
      details{margin-top:8px;font-size:12px;opacity:.8}code{display:block;white-space:pre-wrap;word-break:break-all;margin-top:4px}
      .lbl{font-size:11px;text-anchor:middle;font-weight:600}.node{font-size:12px;fill:#fff;text-anchor:middle;font-weight:700}
      .legend{display:flex;gap:12px;flex-wrap:wrap;font-size:12px;margin:4px 0 8px}
      .empty,.foot{opacity:.7;font-size:13px;padding:6px 0}a{color:${col}}
    </style><ha-card>${this.c.part === "links" ? this.links() : this.c.part === "node" ? this.node() : this.c.part === "map" ? this.map() : this.header()}</ha-card>`;
    this.shadowRoot.querySelectorAll("button.dot").forEach((b) =>
      b.addEventListener("click", () => this._h.callService("switch", "toggle", { entity_id: b.dataset.v })));
    this.shadowRoot.querySelectorAll("button.zone").forEach((b) =>
      b.addEventListener("click", () => this._h.callService("light", "toggle", { entity_id: b.dataset.e })));
  }
}
customElements.define("fx3u-plc-card", Fx3uPlcCard);
window.customCards = window.customCards || [];
window.customCards.push({ type: "fx3u-plc-card", name: "FX3U PLC", description: "Stan PLC i jego powiązania" });
