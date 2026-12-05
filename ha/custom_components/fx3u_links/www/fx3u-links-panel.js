// FX3U links editor panel. Plain web component, no build step.
const TYPES = [["single", "pojedyncze"], ["double", "podwójne"], ["triple", "potrójne"], ["long", "długie"]];
const ACTIONS = [["follow", "jak lampka wirtualna"], ["toggle", "przełącz"], ["on", "włącz"], ["off", "wyłącz"]];
const PLC_ACTIONS = [["toggle", "przełącz"], ["on", "włącz"], ["off", "wyłącz"], ["group", "grupa (wszystkie := NOT odniesienie)"]];
const WLED_CMDS = [["toggle", "przełącz"], ["on", "włącz"], ["off", "wyłącz"], ["preset", "preset nr"], ["effect", "efekt nr"], ["cycle", "kolejny preset od..do"]];
const WLED_PRESS = [["short", "krótkie"], ["long", "długie"], ["double", "podwójne"]];
const oct = (i) => i.toString(8);
const TCOL = ["#1e88e5", "#8e24aa", "#00897b", "#e53935"]; // single, double, triple, long
// every text from HA or MQTT goes through esc() before innerHTML
const esc = (t) => String(t).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);

class Fx3uLinksPanel extends HTMLElement {
  constructor() {
    super();
    this.attachShadow({ mode: "open" });
    this.rows = [];
    this.data = null;
    this.status = "";
    this.dirty = false;
    this.saving = false;
    this.view = "map";
    this.onlyUsed = false;
    this.menu = null; // {i, x, y}: wire menu
    this.plc = {};     // station -> rows executed by the PLC interpreter (schema v3)
    this.plcSt = null;
    this.wled = [];    // HA-only rows: FX3U button -> WLED, WLED button -> FX3U zone
    this.wdirty = false;
  }

  set hass(h) {
    const first = !this._hass;
    this._hass = h;
    if (first) this.load();
  }

  set narrow(v) {}
  set panel(v) {}

  async load() {
    try {
      this.data = await this._hass.callWS({ type: "fx3u_links/get" });
      this.rows = this.data.links.map((r) => ({ ...r }));
      this.plc = JSON.parse(JSON.stringify(this.data.plc || {}));
      this.wled = JSON.parse(JSON.stringify(this.data.wled || []));
      this.wdirty = false;
      if (!this.plcSt) this.plcSt = this.data.stations[0];
      this.dirty = false;
      this.status = "";
    } catch (e) {
      this.status = "Błąd odczytu: " + (e.message || e.code || e);
    }
    this.render();
  }

  name(entity, fallback) {
    const s = this._hass.states[entity];
    return s && s.attributes.friendly_name ? s.attributes.friendly_name.replace(/^FX3U \S+ /, "") : fallback;
  }

  inputName(st, i) {
    return `${String(i).padStart(2, "0")} · ${this.name(`binary_sensor.fx3u_${st}_x${oct(i)}`, "X" + oct(i))}`;
  }

  zoneName(st, z) {
    return `${String(z).padStart(2, "0")} · ${this.name(`light.fx3u_${st}_z${String(z).padStart(2, "0")}`, "Y" + oct(z))}`;
  }

  opts(list, value) {
    return list.map(([v, t]) => `<option value="${esc(v)}"${String(v) === String(value) ? " selected" : ""}>${esc(t)}</option>`).join("");
  }

  stColor(s) { return { plc1: "#1e88e5", plc2: "#f4511e", plc3: "#43a047", plc4: "#8e24aa" }[s] || "#757575"; }

  liveStations(st) { // stations with zone entities in HA (a real node), others are not drawn
    return st.filter((s) => this._hass.states[`light.fx3u_${s}_z00`]);
  }

  mapHtml(st) {
    const live = this.liveStations(st);
    const used = (s, i) => this.rows.some((r) => r.src === s && r.in === i);
    const usedZ = (s, z) => this.rows.some((r) => r.dst === s && r.zone === z);
    let L = "", R = "";
    for (const s of live) {
      L += `<div class="sth" style="background:${this.stColor(s)}">${esc(s.toUpperCase())} · przyciski</div>`;
      R += `<div class="sth" style="background:${this.stColor(s)}">${esc(s.toUpperCase())} · strefy</div>`;
      for (let i = 0; i < 24; i++) {
        if (this.onlyUsed && !used(s, i)) continue;
        const ports = TYPES.map(([t, tl], k) => {
          const u = this.rows.some((r) => r.src === s && r.in === i && r.type === t);
          return `<span class="pt${u ? " used" : ""}" style="color:${TCOL[k]}" data-src="${esc(s)}" data-in="${i}" data-type="${t}" title="${esc(tl)} — przeciągnij na strefę"></span>`;
        }).join("");
        L += `<div class="nd"><span>${esc(this.inputName(s, i))}</span><span class="ports">${ports}</span></div>`;
      }
      for (let z = 0; z < 24; z++) {
        if (this.onlyUsed && !usedZ(s, z)) continue;
        const lit = (this._hass.states[`light.fx3u_${s}_z${String(z).padStart(2, "0")}`] || {}).state === "on";
        R += `<div class="nd zone${lit ? " lit" : ""}" style="border-left-color:${this.stColor(s)}" data-dst="${esc(s)}" data-zone="${z}">${esc(this.zoneName(s, z))}</div>`;
      }
    }
    if (!live.length) return `<div class="card empty">Brak węzłów ze strefami w HA.</div>`;
    const leg = TYPES.map(([t, tl], k) => `<span><b style="color:${TCOL[k]}">●</b> ${esc(tl)}</span>`).join("");
    let menu = "";
    if (this.menu) {
      const r = this.rows[this.menu.i];
      const acts = r.type === "long" ? ACTIONS.filter(([a]) => a === "on" || a === "off") : ACTIONS;
      menu = `<div class="menu" style="left:${this.menu.x}px;top:${this.menu.y}px">
        <div class="t">${esc(r.src.toUpperCase())} X${oct(r.in)} ${esc(TYPES.find(([t]) => t === r.type)[1])} → ${esc(r.dst.toUpperCase())} Y${oct(r.zone)}</div>
        ${acts.map(([a, al]) => `<button class="act${a === r.action ? " on" : ""}" data-a="${a}">${esc(al)}</button>`).join("")}
        <button class="wdel">Usuń połączenie</button><button class="wclose">Zamknij</button></div>`;
    }
    return `<div class="legend">${leg}<span>Przeciągnij kropkę na strefę = nowe połączenie. Kliknij linię = akcja albo usunięcie.</span></div>
      <div class="card"><div class="map" id="map"><div class="col">${L}</div><div></div><div class="col">${R}</div>
      <svg class="wires" id="wires"></svg>${menu}</div></div>`;
  }

  drawWires() {
    const map = this.shadowRoot.getElementById("map"), svg = this.shadowRoot.getElementById("wires");
    if (!map || !svg) return;
    const box = map.getBoundingClientRect();
    const at = (el, right) => { const b = el.getBoundingClientRect();
      return [(right ? b.right : b.left) - box.left, b.top + b.height / 2 - box.top]; };
    let h = "";
    this.rows.forEach((r, i) => {
      const q = (v) => CSS.escape(String(v));
      const p = map.querySelector(`.pt[data-src="${q(r.src)}"][data-in="${q(r.in)}"][data-type="${q(r.type)}"]`);
      const z = map.querySelector(`.nd.zone[data-dst="${q(r.dst)}"][data-zone="${q(r.zone)}"]`);
      if (!p || !z) return;
      const [x1, y1] = at(p, true), [x2, y2] = at(z, false), dx = Math.max(60, (x2 - x1) / 2);
      const k = TYPES.findIndex(([t]) => t === r.type), c = TCOL[k];
      const dash = r.action === "off" ? ' stroke-dasharray="7 5"' : r.action === "on" ? "" : r.action === "follow" ? ' stroke-dasharray="2 4"' : "";
      h += `<path data-i="${i}" d="M${x1},${y1} C${x1 + dx},${y1} ${x2 - dx},${y2} ${x2},${y2}" stroke="${c}"${dash}><title>${esc(ACTIONS.find(([a]) => a === r.action)[1])}</title></path>
        <text x="${x2 - 8}" y="${y2 - 5}" text-anchor="end" fill="${c}">${esc(ACTIONS.find(([a]) => a === r.action)[1])}</text>`;
    });
    svg.innerHTML = h + '<path id="tmp" stroke="var(--primary-color)" stroke-dasharray="4 4"></path>';
    svg.querySelectorAll("path[data-i]").forEach((el) => el.addEventListener("click", (ev) => {
      const b = map.getBoundingClientRect();
      this.menu = { i: +el.dataset.i, x: Math.min(ev.clientX - b.left, b.width - 230), y: ev.clientY - b.top };
      this.render();
    }));
  }

  bindMap() {
    const root = this.shadowRoot, map = root.getElementById("map");
    if (!map) return;
    requestAnimationFrame(() => this.drawWires());
    root.querySelectorAll(".pt").forEach((pt) => pt.addEventListener("pointerdown", (ev) => {
      ev.preventDefault();
      const box = map.getBoundingClientRect(), pb = pt.getBoundingClientRect();
      const x1 = pb.right - box.left, y1 = pb.top + pb.height / 2 - box.top, tmp = root.getElementById("tmp");
      let hot = null;
      const move = (e) => {
        const x2 = e.clientX - box.left, y2 = e.clientY - box.top;
        tmp.setAttribute("d", `M${x1},${y1} C${x1 + 80},${y1} ${x2 - 80},${y2} ${x2},${y2}`);
        const el = root.elementFromPoint ? root.elementFromPoint(e.clientX, e.clientY) : null;
        const z = el && el.closest ? el.closest(".nd.zone") : null;
        if (hot && hot !== z) hot.classList.remove("hot");
        hot = z; if (z) z.classList.add("hot");
      };
      const up = () => {
        window.removeEventListener("pointermove", move); window.removeEventListener("pointerup", up);
        tmp.setAttribute("d", "");
        if (!hot) return;
        const row = { src: pt.dataset.src, in: +pt.dataset.in, type: pt.dataset.type, dst: hot.dataset.dst, zone: +hot.dataset.zone };
        row.action = row.type === "long" ? "off" : "toggle";
        if (!this.rows.some((r) => r.src === row.src && r.in === row.in && r.type === row.type && r.dst === row.dst && r.zone === row.zone)) {
          this.rows.push(row); this.dirty = true;
          this.menu = null;
        }
        this.render();
      };
      window.addEventListener("pointermove", move); window.addEventListener("pointerup", up);
    }));
    root.querySelectorAll(".menu .act").forEach((b) => b.addEventListener("click", () => {
      this.rows[this.menu.i].action = b.dataset.a; this.dirty = true; this.render(); }));
    const d = root.querySelector(".menu .wdel");
    if (d) d.addEventListener("click", () => { this.rows.splice(this.menu.i, 1); this.menu = null; this.dirty = true; this.render(); });
    const c = root.querySelector(".menu .wclose");
    if (c) c.addEventListener("click", () => { this.menu = null; this.render(); });
  }

  plcHtml(st) {
    const s = this.plcSt;
    const rows = this.plc[s];
    const n24 = [...Array(24).keys()];
    const head = `<div class="bar" style="margin:0 0 10px"><label>Sterownik <select id="plcst">${this.opts(st.map((x) => [x, x]), s)}</select></label>
      ${rows ? `<button id="padd">Dodaj wiersz</button><button id="pdef">Domyślne 1:1</button><button id="poff">Wyłącz tabelę w PLC</button>`
        : `<button id="pon">Włącz tabelę w PLC (domyślne 1:1)</button>`}</div>`;
    if (!rows) return `<div class="card">${head}<div class="empty">Tabela w PLC nieużywana: przypisania przycisków są w programie PLC.</div></div>`;
    const body = rows.map((r, i) => {
      const acts = r.type === "long" ? PLC_ACTIONS.filter(([a]) => a === "on" || a === "off") : PLC_ACTIONS;
      const zones = n24.map((z) => `<label class="zc${r.zones.includes(z) ? " on" : ""}" title="${esc(this.zoneName(s, z))}"><input type="checkbox" data-z="${z}"${r.zones.includes(z) ? " checked" : ""}>Y${oct(z)}</label>`).join("");
      return `<tr data-i="${i}">
        <td><select data-k="in">${this.opts(n24.map((k) => [k, this.inputName(s, k)]), r.in)}</select></td>
        <td><select data-k="type">${this.opts(TYPES, r.type)}</select></td>
        <td><select data-k="action">${this.opts(acts, r.action)}</select>
          ${r.action === "group" ? `<br>odniesienie <select data-k="ref">${this.opts(n24.map((k) => [k, "Y" + oct(k)]), r.ref)}</select>` : ""}</td>
        <td class="zs">${zones}</td>
        <td><button class="pdel" title="Usuń wiersz">✕</button></td></tr>`;
    }).join("");
    return `<div class="card">${head}<p>Te wiersze wykonuje program PLC (działają bez Wi-Fi i bez węzła). Zapis nie zatrzymuje
      sterownika. Brak wiersza = przycisk nic nie robi. Gdy PLC straci tabelę, działa awaryjnie 1:1 (pojedyncze kliknięcie
      przełącza własną strefę), a węzeł sam odtwarza tabelę.</p>
      ${rows.length ? `<table><thead><tr><th>Przycisk</th><th>Kliknięcie</th><th>Akcja</th><th>Strefy</th><th></th></tr></thead><tbody>${body}</tbody></table>`
        : `<div class="empty">Tabela pusta: żaden przycisk nic nie robi.</div>`}</div>`;
  }

  wledDevs() {
    const d = { ...((this.data && this.data.wdev) || {}) };
    this.wled.forEach((r) => { if (!d[r.dev]) d[r.dev] = { online: false, name: r.dev }; });
    return Object.entries(d).map(([id, v]) => [id, `${v.name} (${id})${v.online ? "" : " — offline"}`]);
  }

  wledHtml(st) {
    const devs = this.wledDevs(), n24 = [...Array(24).keys()];
    const stOpts = (v) => this.opts(st.map((s) => [s, s]), v);
    const row = (r, i) => r.dir === "to" ? `<tr data-w="${i}">
        <td><select data-k="src">${stOpts(r.src)}</select></td>
        <td><select data-k="in">${this.opts(n24.map((k) => [k, this.inputName(r.src, k)]), r.in)}</select></td>
        <td><select data-k="type">${this.opts(TYPES, r.type)}</select></td><td class="arrow">→</td>
        <td><select data-k="dev">${this.opts(devs, r.dev)}</select></td>
        <td><select data-k="cmd">${this.opts(WLED_CMDS, r.cmd)}</select>
          ${["preset", "effect", "cycle"].includes(r.cmd) ? `<input data-k="val" type="number" min="${r.cmd === "preset" ? 1 : r.cmd === "cycle" ? 2 : 0}" max="250" value="${+r.val || 0}" style="width:70px">` : ""}${r.cmd === "cycle" ? ` od <input data-k="from" type="number" min="1" max="249" value="${+r.from || 1}" style="width:60px">` : ""}</td>
        <td><button class="wdel" title="Usuń wiersz">✕</button></td></tr>` : `<tr data-w="${i}">
        <td><select data-k="dev">${this.opts(devs, r.dev)}</select></td>
        <td><select data-k="btn">${this.opts([0, 1, 2, 3].map((k) => [k, "przycisk " + k]), r.btn)}</select></td>
        <td><select data-k="press">${this.opts(WLED_PRESS, r.press)}</select></td><td class="arrow">→</td>
        <td><select data-k="dst">${stOpts(r.dst)}</select></td>
        <td><select data-k="zone">${this.opts(n24.map((k) => [k, this.zoneName(r.dst, k)]), r.zone)}</select>
          <select data-k="action">${this.opts(ACTIONS.filter(([a]) => a !== "follow"), r.action)}</select></td>
        <td><button class="wdel" title="Usuń wiersz">✕</button></td></tr>`;
    const to = this.wled.map((r, i) => [r, i]).filter(([r]) => r.dir === "to").map(([r, i]) => row(r, i)).join("");
    const fr = this.wled.map((r, i) => [r, i]).filter(([r]) => r.dir === "from").map(([r, i]) => row(r, i)).join("");
    return `<div class="card"><p>Te wiersze wykonuje Home Assistant przez MQTT (wymaga HA, brokera i Wi-Fi). Przycisk FX3U
      zmienia lampkę wirtualną — HA wysyła polecenie do WLED. Przycisk WLED publikuje naciśnięcie — HA włącza/wyłącza strefę.
      Uwaga: przycisk WLED wykonuje też własną akcję (domyślnie przełącza WLED); zmienisz ją w WLED (Config → LED &amp; Hardware → makra przycisku).
      ${devs.length ? "" : "<br><b>Brak urządzeń WLED w MQTT</b> (WLED: Config → Sync → MQTT, topic wled/&lt;id&gt;)."}</p>
      <h3>Przycisk FX3U → WLED</h3>
      ${to ? `<table><thead><tr><th>Sterownik</th><th>Przycisk</th><th>Kliknięcie</th><th></th><th>WLED</th><th>Polecenie</th><th></th></tr></thead><tbody>${to}</tbody></table>` : `<div class="empty">Brak.</div>`}
      <h3>Przycisk WLED → strefa FX3U</h3>
      ${fr ? `<table><thead><tr><th>WLED</th><th>Przycisk</th><th>Naciśnięcie</th><th></th><th>Sterownik</th><th>Strefa i akcja</th><th></th></tr></thead><tbody>${fr}</tbody></table>` : `<div class="empty">Brak.</div>`}
      <div class="bar"><button id="wto"${devs.length ? "" : " disabled"}>Dodaj FX3U → WLED</button>
        <button id="wfrom"${devs.length ? "" : " disabled"}>Dodaj WLED → FX3U</button>
        <button id="wsave" class="primary"${this.wdirty && !this.saving ? "" : " disabled"}>Zapisz</button>
        <button id="reload">Odrzuć zmiany</button><span class="status">${this.status ? esc(this.status) : ""}</span></div></div>`;
  }

  bindWled(st) {
    const root = this.shadowRoot, devs = this.wledDevs();
    const s0 = st[0] || "plc1", d0 = devs.length ? devs[0][0] : "";
    const add = (id, r) => { const b = root.getElementById(id); if (b) b.addEventListener("click", () => { this.wled.push(r()); this.wdirty = true; this.render(); }); };
    add("wto", () => ({ dir: "to", src: s0, type: "single", in: 0, dev: d0, cmd: "toggle", val: 0 }));
    add("wfrom", () => ({ dir: "from", dev: d0, btn: 0, press: "short", dst: s0, zone: 0, action: "toggle" }));
    root.querySelectorAll("tr[data-w]").forEach((tr) => {
      const r = this.wled[+tr.dataset.w];
      tr.querySelectorAll("select, input").forEach((el) => el.addEventListener("change", () => {
        if (this.saving) { this.render(); return; } // no edits while a save runs
        const k = el.dataset.k, v = el.value;
        r[k] = ["in", "zone", "btn", "val", "from"].includes(k) ? +v : v;
        if (k === "cmd") { r.val = v === "preset" ? 1 : v === "cycle" ? 2 : 0; if (v === "cycle") r.from = 1; else delete r.from; }
        this.wdirty = true; this.render();
      }));
      tr.querySelector(".wdel").addEventListener("click", () => { this.wled.splice(+tr.dataset.w, 1); this.wdirty = true; this.render(); });
    });
    root.getElementById("reload").addEventListener("click", () => this.load());
    root.getElementById("wsave").addEventListener("click", async () => {
      if (this.saving) return;
      this.saving = true; this.status = "zapis…"; this.render();
      try {
        const r = await this._hass.callWS({ type: "fx3u_links/save_wled", wled: this.wled });
        // refresh only the WLED part; other tabs keep their unsaved edits
        const d = await this._hass.callWS({ type: "fx3u_links/get" });
        this.data.wled = d.wled; this.data.wdev = d.wdev;
        this.wled = JSON.parse(JSON.stringify(d.wled || []));
        this.wdirty = false;
        this.status = `zapisano ${r.n} wierszy WLED`;
      } catch (e) {
        this.status = "Błąd: " + (e.message || e.code || e);
      } finally {
        this.saving = false; this.render();
      }
    });
  }

  bindPlc() {
    const root = this.shadowRoot, s = this.plcSt;
    const sel = root.getElementById("plcst");
    if (!sel) return;
    sel.addEventListener("change", () => { this.plcSt = sel.value; this.render(); });
    const one = (b) => ({ type: "single", in: b, zones: [b], action: "toggle" });
    const def = () => [...Array(24).keys()].map(one);
    const on = (id, f) => { const b = root.getElementById(id); if (b) b.addEventListener("click", () => { f(); this.dirty = true; this.render(); }); };
    on("pon", () => { this.plc[s] = def(); });
    on("pdef", () => { if (confirm("Zastąpić wszystkie wiersze tej stacji przypisaniami 1:1?")) this.plc[s] = def(); });
    on("poff", () => { if (confirm("Węzeł przestanie zarządzać tabelą w PLC (PLC zachowa ostatnią). Dalej?")) delete this.plc[s]; });
    on("padd", () => {
      const used = new Set(this.plc[s].map((r) => r.type + r.in));
      const b = [...Array(24).keys()].find((k) => !used.has("single" + k));
      this.plc[s].push(one(b === undefined ? 0 : b));
    });
    const rows = this.plc[s];
    root.querySelectorAll(".plc tr[data-i], tr[data-i]").forEach((tr) => {
      if (!tr.querySelector(".pdel")) return;
      const r = rows[+tr.dataset.i];
      tr.querySelectorAll("select").forEach((el) => el.addEventListener("change", () => {
        const k = el.dataset.k, v = el.value;
        r[k] = k === "in" || k === "ref" ? +v : v;
        if (k === "type" && v === "long" && !["on", "off"].includes(r.action)) r.action = "off";
        if (r.action === "group" && r.ref === undefined) r.ref = r.zones[0];
        if (r.action !== "group") delete r.ref;
        this.dirty = true; this.render();
      }));
      tr.querySelectorAll("input[data-z]").forEach((el) => el.addEventListener("change", () => {
        const z = +el.dataset.z;
        r.zones = el.checked ? [...new Set([...r.zones, z])].sort((a, b) => a - b) : r.zones.filter((x) => x !== z);
        this.dirty = true; this.render();
      }));
      tr.querySelector(".pdel").addEventListener("click", () => { rows.splice(+tr.dataset.i, 1); this.dirty = true; this.render(); });
    });
  }

  render() {
    const st = this.data ? this.data.stations : [];
    const stOpts = (v) => this.opts(st.map((s) => [s, s]), v);
    const n24 = [...Array(24).keys()];
    const rows = this.rows.map((r, i) => {
      const acts = r.type === "long" ? ACTIONS.filter(([a]) => a === "on" || a === "off") : ACTIONS;
      return `<tr data-i="${i}">
        <td><select data-k="src">${stOpts(r.src)}</select></td>
        <td><select data-k="in">${this.opts(n24.map((k) => [k, this.inputName(r.src, k)]), r.in)}</select></td>
        <td><select data-k="type">${this.opts(TYPES, r.type)}</select></td>
        <td class="arrow">→</td>
        <td><select data-k="dst">${stOpts(r.dst)}</select></td>
        <td><select data-k="zone">${this.opts(n24.map((k) => [k, this.zoneName(r.dst, k)]), r.zone)}</select></td>
        <td><select data-k="action">${this.opts(acts, r.action)}</select></td>
        <td><button class="del" title="Usuń wiersz">✕</button></td></tr>`;
    }).join("");
    const res = this.data ? Object.entries(this.data.results || {}).map(([s, v]) => `${esc(s)}: ${esc(v)}`).join(", ") : "";
    this.shadowRoot.innerHTML = `
      <style>
        :host { display: block; padding: 16px; color: var(--primary-text-color); background: var(--primary-background-color); min-height: 100vh; box-sizing: border-box; }
        h1 { font-size: 22px; font-weight: 400; margin: 0 0 4px; }
        p { color: var(--secondary-text-color); margin: 0 0 16px; max-width: 900px; }
        .card { background: var(--card-background-color); border-radius: 12px; padding: 12px; overflow-x: auto; box-shadow: var(--ha-card-box-shadow, none); border: 1px solid var(--divider-color); }
        table { border-collapse: collapse; width: 100%; }
        th { text-align: left; font-weight: 500; font-size: 13px; color: var(--secondary-text-color); padding: 6px; }
        td { padding: 4px 6px; border-top: 1px solid var(--divider-color); }
        select { font: inherit; padding: 6px; border-radius: 6px; border: 1px solid var(--divider-color); background: var(--card-background-color); color: inherit; max-width: 220px; }
        .arrow { color: var(--secondary-text-color); font-size: 18px; }
        button { font: inherit; padding: 8px 14px; border-radius: 8px; border: 1px solid var(--divider-color); background: var(--card-background-color); color: inherit; cursor: pointer; }
        button.primary { background: var(--primary-color); color: var(--text-primary-color, #fff); border: none; }
        button.primary[disabled] { opacity: .5; cursor: default; }
        button.del { padding: 4px 10px; }
        .bar { display: flex; gap: 8px; align-items: center; margin-top: 12px; flex-wrap: wrap; }
        .status { color: var(--secondary-text-color); }
        .empty { padding: 16px; color: var(--secondary-text-color); }
        .tabs { display: flex; gap: 6px; align-items: center; margin-bottom: 10px; }
        .tab.on { background: var(--primary-color); color: var(--text-primary-color, #fff); border: none; }
        .chk { margin-left: 12px; color: var(--secondary-text-color); }
        .map { position: relative; display: grid; grid-template-columns: minmax(220px, 300px) 1fr minmax(200px, 280px); gap: 0; user-select: none; }
        .col { display: flex; flex-direction: column; gap: 4px; z-index: 1; }
        .sth { font-weight: 600; margin: 10px 0 2px; padding: 4px 10px; border-radius: 8px; color: #fff; }
        .nd { display: flex; align-items: center; justify-content: space-between; gap: 8px; padding: 4px 8px; min-height: 26px;
          border-radius: 8px; border: 1px solid var(--divider-color); background: var(--card-background-color); font-size: 13px; }
        .nd.zone { border-left-width: 4px; cursor: copy; }
        .nd.zone.lit { background: rgba(255,193,7,.18); }
        .nd.zone.hot { outline: 2px solid var(--primary-color); }
        .ports { display: flex; gap: 5px; }
        .pt { width: 14px; height: 14px; border-radius: 50%; border: 2px solid; cursor: crosshair; background: var(--card-background-color); touch-action: none; }
        .pt.used { background: currentColor; }
        svg.wires { position: absolute; inset: 0; width: 100%; height: 100%; pointer-events: none; overflow: visible; }
        svg.wires path { fill: none; stroke-width: 3; pointer-events: stroke; cursor: pointer; }
        svg.wires path:hover { stroke-width: 6; }
        svg.wires text { font-size: 11px; paint-order: stroke; stroke: var(--card-background-color); stroke-width: 3px; }
        .legend { display: flex; gap: 14px; flex-wrap: wrap; font-size: 12px; color: var(--secondary-text-color); margin: 8px 0; }
        .menu { position: absolute; z-index: 5; background: var(--card-background-color); border: 1px solid var(--divider-color);
          border-radius: 10px; padding: 8px; display: flex; flex-direction: column; gap: 4px; box-shadow: 0 4px 14px rgba(0,0,0,.25); }
        .menu .t { font-size: 12px; color: var(--secondary-text-color); margin-bottom: 2px; }
        td.zs { display: flex; flex-wrap: wrap; gap: 3px; max-width: 520px; }
        .zc { font-size: 11px; padding: 2px 5px; border-radius: 6px; border: 1px solid var(--divider-color); cursor: pointer; }
        .zc.on { background: var(--primary-color); color: var(--text-primary-color, #fff); }
        .zc input { display: none; }
        .menu button.on { background: var(--primary-color); color: var(--text-primary-color, #fff); border: none; }
      </style>
      <h1>Powiązania przycisków (ESP-NOW)</h1>
      <p>Kliknięcie przycisku na sterowniku źródłowym przełącza jego lampkę wirtualną. Wiersz mówi, co ta zmiana robi ze
      strefą sterownika docelowego. „Jak lampka wirtualna” = strefa włączona, gdy lampka świeci. Długie kliknięcie: tylko
      włącz/wyłącz (np. wyłączenie grupy). Zapis podpisuje tabelę i wysyła ją do wszystkich węzłów.</p>
      <div class="tabs"><button class="tab${this.view === "map" ? " on" : ""}" data-v="map">Mapa</button>
        <button class="tab${this.view === "table" ? " on" : ""}" data-v="table">Tabela</button>
        <button class="tab${this.view === "plc" ? " on" : ""}" data-v="plc">Przyciski (PLC)</button>
        <button class="tab${this.view === "wled" ? " on" : ""}" data-v="wled">WLED</button>
        ${this.view === "map" ? `<label class="chk"><input type="checkbox" id="used"${this.onlyUsed ? " checked" : ""}> tylko używane</label>` : ""}</div>
      ${this.view === "wled" ? this.wledHtml(st) : this.view === "plc" ? this.plcHtml(st) : this.view === "map" ? this.mapHtml(st) : `<div class="card">
        ${this.rows.length ? `<table><thead><tr><th>Źródło</th><th>Przycisk</th><th>Kliknięcie</th><th></th><th>Cel</th><th>Strefa</th><th>Akcja</th><th></th></tr></thead><tbody>${rows}</tbody></table>`
          : `<div class="empty">Brak powiązań.</div>`}
      </div>`}
      ${this.view === "wled" ? "" : `<div class="bar">
        ${this.view === "plc" ? "" : `<button id="add">Dodaj wiersz</button>`}
        <button id="save" class="primary"${this.dirty && !this.saving ? "" : " disabled"}>Zapisz i wyślij</button>
        <button id="reload">Odrzuć zmiany</button>
        <span class="status">${this.data ? `Wersja tabeli: ${this.data.ver}` : ""}${res ? ` · węzły: ${res}` : ""}${this.status ? ` · ${esc(this.status)}` : ""}</span>
      </div>`}`;
    const root = this.shadowRoot;
    root.querySelectorAll(".tab").forEach((b) => b.addEventListener("click", () => { this.view = b.dataset.v; this.menu = null; this.render(); }));
    const u = root.getElementById("used");
    if (u) u.addEventListener("change", () => { this.onlyUsed = u.checked; this.render(); });
    if (this.view === "wled") { this.bindWled(st); return; }
    this.bindMap();
    if (this.view === "plc") { this.bindPlc(); this.bindBar(st); return; }
    root.querySelectorAll("select").forEach((el) => el.addEventListener("change", (ev) => {
      const i = +ev.target.closest("tr").dataset.i, k = ev.target.dataset.k;
      const v = ev.target.value;
      this.rows[i][k] = k === "in" || k === "zone" ? +v : v;
      if (k === "type" && v === "long" && !["on", "off"].includes(this.rows[i].action)) this.rows[i].action = "off";
      this.dirty = true;
      this.render();
    }));
    root.querySelectorAll("button.del").forEach((el) => el.addEventListener("click", (ev) => {
      this.rows.splice(+ev.target.closest("tr").dataset.i, 1);
      this.dirty = true;
      this.render();
    }));
    this.bindBar(st);
  }

  bindBar(st) {
    const root = this.shadowRoot;
    const add = root.getElementById("add");
    if (add) add.addEventListener("click", () => {
      const last = this.rows[this.rows.length - 1];
      const s0 = st[0] || "plc1";
      this.rows.push(last ? { ...last } : { src: s0, type: "single", in: 0, dst: s0, zone: 0, action: "toggle" });
      this.dirty = true;
      this.render();
    });
    root.getElementById("reload").addEventListener("click", () => this.load());
    root.getElementById("save").addEventListener("click", async () => {
      if (this.saving) return; // no double save
      this.saving = true;
      this.status = "wysyłanie…";
      this.render();
      try {
        const r = await this._hass.callWS({ type: "fx3u_links/save", links: this.rows, plc: this.plc });
        this.status = `wysłano wersję ${r.ver} (${r.bytes} B)`;
        await new Promise((ok) => setTimeout(ok, 2500));
        const st2 = this.status;
        await this.load();
        this.status = st2;
        this.render();
      } catch (e) {
        this.status = "Błąd: " + (e.message || e.code || e);
        this.render();
      } finally {
        this.saving = false;
        this.render();
      }
    });
  }
}

customElements.define("fx3u-links-panel", Fx3uLinksPanel);
