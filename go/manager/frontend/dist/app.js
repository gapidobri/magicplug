// MagicQ Plugin Manager UI. Talks to the Go side through Wails bindings (window.go.main.App).
const api = () => window.go.main.App;
const $ = (s) => document.querySelector(s);
const esc = (s) => String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

let status = null;
let plugins = [];

// Permissions that change MagicQ (highlighted); see docs/PROTOCOL.md → Permissions.
const PERM = {
  "show.read": "Read the show", "playback.control": "Control playbacks", "exec.control": "Use exec items",
  "programmer": "Use the programmer", "cue.edit": "Edit cues", "remote.command": "Remote Protocol commands",
  "ui": "Add menu items", "app": "Control MagicQ & plugins", "midi": "MIDI", "audio": "Audio", "network": "Network", "files": "Files",
};

function toast(msg, bad) {
  const t = $("#toast");
  t.textContent = msg;
  t.className = "toast show" + (bad ? " bad" : "");
  clearTimeout(toast.t);
  toast.t = setTimeout(() => (t.className = "toast"), bad ? 5000 : 2500);
}

async function run(fn, okMsg) {
  try {
    const r = await fn();
    if (okMsg) toast(okMsg);
    return r;
  } catch (e) {
    toast(String(e), true);
    throw e;
  }
}

function confirmDialog(title, text, okLabel, extra) {
  return new Promise((resolve) => {
    const d = $("#confirm");
    $("#confirm-title").textContent = title;
    $("#confirm-text").textContent = text;
    $("#confirm-ok").textContent = okLabel;
    $("#confirm-extra").innerHTML = extra ? `<input type="checkbox" id="confirm-check"> ${esc(extra)}` : "";
    d.onclose = () => resolve(d.returnValue === "ok" ? { checked: !!$("#confirm-check")?.checked } : null);
    d.showModal();
  });
}

// ---- navigation ----
function show(page) {
  document.querySelectorAll("nav a").forEach((a) => a.classList.toggle("active", a.dataset.page === page));
  document.querySelectorAll(".page").forEach((p) => p.classList.toggle("active", p.id === "page-" + page));
  if (page === "logs") startLog();
  else stopLog();
}
document.querySelectorAll("nav a").forEach((a) => (a.onclick = () => show(a.dataset.page)));

// ---- status ----
function magicqState(s) {
  if (!s.magicq.found) return { dot: "bad", title: "MagicQ not found", sub: "Install MagicQ, or choose where it is in Setup." };
  if (!s.installed) return { dot: "warn", title: "magicplug is not installed", sub: "Set it up once; MagicQ itself is never modified." };
  if (s.running && s.connected && s.safeMode) return { dot: "warn", title: "MagicQ is running in safe start", sub: "Plugins were not started (Shift was held). Use Reload on the Plugins page to start them." };
  if (s.running && s.connected) return { dot: "ok", title: "MagicQ is running with plugins", sub: `magicplug ${esc(s.coreVersion)} is active.` };
  if (s.running) return { dot: "warn", title: "MagicQ is running without plugins", sub: "It was opened from the Dock or Finder. Quit MagicQ, then open it here to use plugins." };
  return { dot: "", title: "MagicQ is closed", sub: "Open it from here (or with the “MagicQ (magicplug)” app) to load plugins. Hold Shift while it opens to start without plugins." };
}

function renderStatus() {
  const s = status;
  if (!s) return;
  const st = magicqState(s);
  const running = plugins.filter((p) => p.state === "running").length;
  $("#hero").innerHTML = `
    <span class="dot big-dot ${st.dot}"></span>
    <div class="text"><div class="title">${st.title}</div><div class="sub">${st.sub}</div></div>
    ${s.installed ? (s.running ? "" : `<button class="primary big" id="btn-open">Open MagicQ with plugins</button>`) : `<button class="primary big" id="btn-gosetup">Set up</button>`}`;
  $("#btn-open") && ($("#btn-open").onclick = () => run(() => api().OpenMagicQ(), "Opening MagicQ…"));
  $("#btn-gosetup") && ($("#btn-gosetup").onclick = () => show("setup"));

  const alerts = [];
  if (s.magicq.found && !s.magicq.supported)
    alerts.push(`<div class="alert">MagicQ ${esc(s.magicq.version)} isn't a version this magicplug was built for (${esc(s.supportedMagicq.join(", "))}). Features whose MagicQ code changed switch themselves off; plugins may only partly work.</div>`);
  if (s.coreInstalled && s.coreAvailable && !s.coreCurrent)
    alerts.push(`<div class="alert">The installed magicplug core differs from the one in this Manager. <button id="btn-upd-core">Update core</button></div>`);
  $("#facts").innerHTML = alerts.join("") + `
    <div class="fact"><div class="k">MagicQ</div><div class="v"><span class="dot ${s.magicq.found ? (s.magicq.supported ? "ok" : "warn") : "bad"}"></span>${s.magicq.found ? esc(s.magicq.version) : "not found"}</div><div class="s">${esc(s.magicq.app || "")}</div></div>
    <div class="fact"><div class="k">magicplug core</div><div class="v"><span class="dot ${s.coreInstalled ? (s.coreCurrent || !s.coreAvailable ? "ok" : "warn") : "bad"}"></span>${s.coreInstalled ? (s.coreCurrent ? "installed, up to date" : "installed") : "not installed"}</div><div class="s">${s.connected ? "loaded in MagicQ: " + esc(s.coreVersion) : "loads when MagicQ opens"}</div></div>
    <div class="fact"><div class="k">Launcher</div><div class="v"><span class="dot ${s.launcherOk ? "ok" : "bad"}"></span>${s.launcherOk ? "MagicQ (magicplug)" : "missing"}</div><div class="s">${esc(s.launcher)}</div></div>
    <div class="fact"><div class="k">Plugins</div><div class="v">${plugins.length} installed${s.connected ? `, ${running} running` : ""}</div><div class="s">${plugins.filter((p) => !p.enabled).length} disabled</div></div>`;
  $("#btn-upd-core") && ($("#btn-upd-core").onclick = installNow);

  $("#side-status").innerHTML = `<span class="dot ${st.dot}"></span> ${st.title}`;
  renderSetup();
}

// ---- plugins ----
function stateDot(p) {
  return { running: "ok", crashing: "warn", failed: "bad", incompatible: "bad", disabled: "", stopped: "", closed: "" }[p.state] ?? "";
}

function renderPlugins() {
  $("#nav-count").textContent = plugins.length || "";
  const live = status?.connected;
  $("#plugins-note").textContent = live ? "Live from MagicQ." : "MagicQ is closed: enabled plugins start when it opens. You can still enable or disable them.";
  $("#btn-reload").disabled = $("#btn-stopall").disabled = !live;
  if (!plugins.length) {
    $("#plugin-list").innerHTML = `<div class="empty">No plugins installed yet.<br>Installing from GitHub comes in the next version; for now copy a plugin folder into<br><code>${esc(status?.supportDir || "")}/plugins</code></div>`;
    return;
  }
  $("#plugin-list").innerHTML = plugins.map((p) => {
    const btn = (action, label, cls = "") => `<button data-id="${esc(p.id)}" data-action="${action}" class="${cls}">${label}</button>`;
    const acts = [];
    if (live && p.state === "running") acts.push(btn("restart", "Restart"), btn("stop", "Stop"));
    else if (live && p.enabled && p.state !== "incompatible") acts.push(btn("start", "Start"));
    acts.push(p.enabled ? btn("disable", "Disable") : btn("enable", "Enable", "primary"));
    const links = `<div class="links"><a data-id="${esc(p.id)}" data-action="log">Log</a><a data-id="${esc(p.id)}" data-action="reveal">Show in Finder</a><span class="pid">${esc(p.id)}</span></div>`;
    const perms = (p.permissions || []).map((x) => `<span class="chip ${x === "show.read" ? "" : "strong"}" title="${esc(x)}">${esc(PERM[x] || x)}</span>`).join("");
    return `<div class="plugin">
      <div class="top"><span class="dot ${stateDot(p)}"></span><span class="name">${esc(p.name)}</span><span class="ver">${esc(p.version)}${p.author ? " · " + esc(p.author) : ""}</span><span class="state" title="${esc(p.status)}">${esc(p.state === "running" ? "running" : p.status)}</span></div>
      <div class="desc">${esc(p.description)}</div>
      <div class="chips">${perms}</div>
      ${(p.problems || []).map((x) => `<div class="problem">⚠ ${esc(x)}</div>`).join("")}
      ${links}
      <div class="actions">${acts.join("")}</div>
    </div>`;
  }).join("");
}

$("#plugin-list").onclick = async (e) => {
  const b = e.target.closest("[data-action]");
  if (!b) return;
  const { id, action } = b.dataset;
  if (action === "log") { show("logs"); $("#log-source").value = id; startLog(true); return; }
  if (action === "reveal") return run(() => api().RevealPlugin(id));
  await run(() => api().PluginAction(id, action), `${action} ${id}`);
  refreshPlugins();
};
$("#btn-reload").onclick = () => run(() => api().ReloadPlugins(), "Plugins reloaded");
$("#btn-stopall").onclick = async () => {
  if (await confirmDialog("Stop all plugins?", "Every plugin stops now. They start again with MagicQ or with Reload.", "Stop all")) run(() => api().StopAll(), "All plugins stopped");
};

async function refreshPlugins() {
  try { plugins = await api().Plugins(); } catch (e) { plugins = []; }
  renderPlugins();
  renderStatus();
  fillLogSources();
}

// ---- logs ----
let logTimer = null, logOffset = -1, logSource = "core";
function fillLogSources() {
  const sel = $("#log-source"), cur = sel.value || logSource;
  sel.innerHTML = `<option value="core">magicplug core</option>` + plugins.map((p) => `<option value="${esc(p.id)}">${esc(p.name)}</option>`).join("");
  sel.value = [...sel.options].some((o) => o.value === cur) ? cur : "core";
}
function colourLog(text) {
  return esc(text).split("\n").map((l) => /error|failed|crash|refused|cannot|panic/i.test(l) ? `<span class="err">${l}</span>` : l.startsWith("---- ") ? `<span class="sep">${l}</span>` : l).join("\n");
}
async function pollLog() {
  try {
    const ch = await api().ReadLog(logSource, logOffset);
    const el = $("#log");
    if (ch.reset || logOffset < 0) el.innerHTML = "";
    if (ch.text) {
      el.insertAdjacentHTML("beforeend", colourLog(ch.text));
      if (el.childNodes.length > 4000) el.innerHTML = el.innerHTML.slice(-400000);
      if ($("#log-follow").checked) el.scrollTop = el.scrollHeight;
    }
    if (!ch.text && logOffset < 0) el.innerHTML = `<span class="sep">(empty)</span>`;
    logOffset = ch.offset;
  } catch (e) {
    $("#log").textContent = String(e);
  }
}
function startLog(reset) {
  const src = $("#log-source").value || "core";
  if (reset || src !== logSource) { logSource = src; logOffset = -1; }
  stopLog();
  pollLog();
  logTimer = setInterval(pollLog, 700);
}
function stopLog() { clearInterval(logTimer); logTimer = null; }
$("#log-source").onchange = () => startLog(true);
$("#btn-log-open").onclick = () => run(() => api().RevealLog(logSource));
$("#btn-diag").onclick = () => run(() => api().CopyDiagnostics(), "Diagnostics copied to the clipboard");

// ---- setup ----
async function installNow() {
  if (status?.running && status?.connected)
    toast("MagicQ keeps the core it loaded until you restart it.");
  status = await run(() => api().Install(), "magicplug installed");
  renderStatus();
}

function renderSetup() {
  const s = status;
  const step = (n, done, title, body) => `<div class="step ${done ? "done" : ""}"><div class="n">${done ? "✓" : n}</div><div class="body"><h2>${title}</h2>${body}</div></div>`;
  let html = `<div class="steps">`;
  html += step(1, s.magicq.found, "Find MagicQ",
    s.magicq.found
      ? `<p>MagicQ ${esc(s.magicq.version)} at <code>${esc(s.magicq.app)}</code>${s.magicq.supported ? "" : ` — not a tested version (${esc(s.supportedMagicq.join(", "))})`}.</p><div class="row"><button id="btn-choose">Choose another…</button></div>`
      : `<p>MagicQ wasn't found in /Applications.</p><div class="row"><button id="btn-choose" class="primary">Choose MagicQ.app…</button></div>`);
  html += step(2, s.installed && (s.coreCurrent || !s.coreAvailable), s.installed ? "magicplug is installed" : "Install magicplug",
    `<p>Copies the magicplug core to <code>${esc(s.supportDir)}</code> and creates <code>${esc(s.launcher)}</code>, which opens the original MagicQ with plugins. MagicQ itself is not changed; opening it normally still gives plain MagicQ.</p>
     <div class="row">${s.installed ? `<button id="btn-install">${s.coreCurrent || !s.coreAvailable ? "Repair" : "Update core"}</button>` : `<button id="btn-install" class="primary" ${s.magicq.found && s.coreAvailable ? "" : "disabled"}>Install</button>`}
     ${s.coreAvailable ? "" : `<span class="note">This Manager build has no core to install.</span>`}</div>`);
  html += step(3, s.installed && s.connected, "Open MagicQ with plugins",
    `<p>Use the button on the Overview page or the “MagicQ (magicplug)” app in your Applications folder. Tip: put that app in the Dock instead of MagicQ.</p>
     <div class="row"><button id="btn-open2" ${s.installed && !s.running ? "" : "disabled"}>Open MagicQ</button></div>`);
  if (s.installed || s.coreInstalled)
    html += `<div class="step"><div class="n">×</div><div class="body"><h2>Uninstall</h2><p>Removes the launcher and the core. Your plugins and their settings stay unless you choose otherwise.</p><div class="row"><button id="btn-uninstall" class="danger">Uninstall…</button></div></div></div>`;
  html += `</div>`;
  $("#setup").innerHTML = html;
  $("#btn-choose").onclick = async () => { status = await run(() => api().ChooseMagicQ()); renderStatus(); };
  $("#btn-install").onclick = installNow;
  $("#btn-open2").onclick = () => run(() => api().OpenMagicQ(), "Opening MagicQ…");
  $("#btn-uninstall") && ($("#btn-uninstall").onclick = async () => {
    const r = await confirmDialog("Uninstall magicplug?", "MagicQ will open without plugins. " + (s.running ? "A running MagicQ keeps magicplug until it quits." : ""), "Uninstall", "Also delete plugins, settings and logs");
    if (!r) return;
    status = await run(() => api().Uninstall(r.checked), "magicplug uninstalled");
    refreshPlugins();
  });
}

// ---- start ----
async function init() {
  status = await api().Status();
  await refreshPlugins();
  if (!status.installed) show("setup");
  window.runtime.EventsOn("status", (s) => { status = s; renderStatus(); renderPlugins(); });
  window.runtime.EventsOn("plugins", () => refreshPlugins());
}
window.addEventListener("load", () => {
  const wait = () => (window.go?.main?.App && window.runtime ? init() : setTimeout(wait, 20));
  wait();
});
