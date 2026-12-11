// MagicQ Plugin Manager UI. Talks to the Go side through Wails bindings (window.go.main.App).
const api = () => window.go.main.App;
const $ = (s) => document.querySelector(s);
const esc = (s) => String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));

let status = null;
let managerVersion = "";
let managerUpdate = null; // {current, latest, newer, notes, url}
let plugins = [];

// Permissions that change MagicQ (highlighted); see docs/PROTOCOL.md → Permissions.
const PERM = {
  "show.read": "Read the show", "playback.control": "Control playbacks", "exec.control": "Use exec items", "timecode": "Control timecode",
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
  if (managerUpdate?.newer)
    alerts.push(`<div class="alert">Plugin Manager ${esc(managerUpdate.latest)} is available (you have ${esc(managerUpdate.current)}). <button id="btn-upd-mgr">Update and restart</button></div>`);
  if (s.coreInstalled && s.coreAvailable && !s.coreCurrent)
    alerts.push(`<div class="alert">The installed magicplug core differs from the one in this Manager. <button id="btn-upd-core">Update core</button></div>`);
  $("#facts").innerHTML = alerts.join("") + `
    <div class="fact"><div class="k">MagicQ</div><div class="v"><span class="dot ${s.magicq.found ? (s.magicq.supported ? "ok" : "warn") : "bad"}"></span>${s.magicq.found ? esc(s.magicq.version) : "not found"}</div><div class="s">${esc(s.magicq.app || "")}</div></div>
    <div class="fact"><div class="k">magicplug core</div><div class="v"><span class="dot ${s.coreInstalled ? (s.coreCurrent || !s.coreAvailable ? "ok" : "warn") : "bad"}"></span>${s.coreInstalled ? (s.coreCurrent ? "installed, up to date" : "installed") : "not installed"}</div><div class="s">${s.connected ? "loaded in MagicQ: " + esc(s.coreVersion) : "loads when MagicQ opens"}</div></div>
    <div class="fact"><div class="k">Launcher</div><div class="v"><span class="dot ${s.launcherOk ? "ok" : "bad"}"></span>${s.launcherOk ? "MagicQ (magicplug)" : "missing"}</div><div class="s">${esc(s.launcher)}</div></div>
    <div class="fact"><div class="k">Plugin Manager</div><div class="v">${esc(managerVersion)}</div><div class="s">${managerUpdate && !managerUpdate.newer && managerUpdate.latest ? "up to date" : ""}</div><button id="btn-chk-mgr">Check for updates</button></div>
    <div class="fact"><div class="k">Plugins</div><div class="v">${plugins.length} installed${s.connected ? `, ${running} running` : ""}</div><div class="s">${plugins.filter((p) => !p.enabled).length} disabled</div></div>`;
  $("#btn-upd-core") && ($("#btn-upd-core").onclick = installNow);
  $("#btn-chk-mgr").onclick = async () => {
    try {
      managerUpdate = await api().CheckManagerUpdate();
      toast(managerUpdate.newer ? `Version ${managerUpdate.latest} is available` : managerUpdate.latest ? "The Plugin Manager is up to date" : "No release published yet");
    } catch (e) { toast(String(e), true); }
    renderStatus();
  };
  $("#btn-upd-mgr") && ($("#btn-upd-mgr").onclick = async () => {
    if (!(await confirmDialog(`Update to ${managerUpdate.latest}?`, "Downloads the new version, checks its signature and restarts the Plugin Manager. MagicQ and its plugins keep running. Afterwards the Overview offers to update the core inside MagicQ.", "Update")))
      return;
    toast("Downloading and checking the update…");
    run(() => api().InstallManagerUpdate());
  });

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
    $("#plugin-list").innerHTML = `<div class="empty">No plugins installed yet.<br>Use <b>Install from GitHub…</b> with the repository of a plugin.</div>`;
    return;
  }
  $("#plugin-list").innerHTML = plugins.map((p) => {
    const btn = (action, label, cls = "") => `<button data-id="${esc(p.id)}" data-action="${action}" class="${cls}">${label}</button>`;
    const acts = [];
    if (live && p.state === "running") acts.push(btn("restart", "Restart"), btn("stop", "Stop"));
    else if (live && p.enabled && p.state !== "incompatible") acts.push(btn("start", "Start"));
    acts.push(p.enabled ? btn("disable", "Disable") : btn("enable", "Enable", "primary"));
    if (p.update) acts.unshift(btn("update", "Update…", "primary"));
    if (p.settings?.length) acts.unshift(btn("settings", "Settings…"));
    const link = (action, label, cls = "") => `<a data-id="${esc(p.id)}" data-action="${action}" class="${cls}">${label}</a>`;
    const links = `<div class="links">${link("log", "Log")}${link("reveal", "Show in Finder")}${p.repo ? link("repo", esc(p.repo)) : ""}${p.hasPrev ? link("rollback", "Roll back to " + esc(p.prevVersion || "previous")) : ""}${link("remove", "Remove…", "danger-link")}<span class="pid">${esc(p.id)}</span></div>`;
    const extra = (p.update ? `<span class="badge">${esc(p.update)} available</span>` : "") + (p.pending ? `<span class="badge">${esc(p.pending)} installs at next MagicQ start</span>` : "");
    const perms = (p.permissions || []).map((x) => `<span class="chip ${x === "show.read" ? "" : "strong"}" title="${esc(x)}">${esc(PERM[x] || x)}</span>`).join("");
    return `<div class="plugin">
      <div class="top"><span class="dot ${stateDot(p)}"></span><span class="name">${esc(p.name)}</span><span class="ver">${esc(p.version)}${p.author ? " · " + esc(p.author) : ""}</span><span class="state" title="${esc(p.status)}">${esc(p.state === "running" ? "running" : p.status)}</span>${extra}</div>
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
  const p = plugins.find((x) => x.id === id);
  if (action === "repo") return run(() => api().OpenURL("https://github.com/" + p.repo));
  if (action === "update") return openInstall(p.repo);
  if (action === "settings") return openSettings(id);
  if (action === "rollback") {
    if (await confirmDialog(`Roll back ${p.name}?`, `Goes back to version ${p.prevVersion || "(previous)"}. ${p.state === "running" ? "The plugin restarts; other plugins keep running. " : ""}You can switch back the same way.`, "Roll back"))
      await run(() => api().RollbackPlugin(id), `${p.name} rolled back`);
    return refreshPlugins();
  }
  if (action === "remove") {
    const r = await confirmDialog(`Remove ${p.name}?`, "Stops the plugin and deletes it.", "Remove", "Also delete its settings");
    if (r) await run(() => api().RemovePlugin(id, !r.checked), `${p.name} removed`);
    return refreshPlugins();
  }
  await run(() => api().PluginAction(id, action), `${action} ${id}`);
  refreshPlugins();
};
$("#btn-install-gh").onclick = () => openInstall("");
$("#btn-updates").onclick = async () => {
  const b = $("#btn-updates");
  b.disabled = true;
  try {
    const ups = await api().CheckUpdates();
    toast(ups.length ? `${ups.length} update${ups.length > 1 ? "s" : ""} available` : "All plugins are up to date");
  } catch (e) { toast(String(e), true); }
  b.disabled = false;
  refreshPlugins();
};

// ---- settings ----
// Values travel as JSON in data attributes so numbers stay numbers.
const enc = (v) => esc(JSON.stringify(v ?? null));
let settingsView = null;

async function openSettings(id) {
  try { settingsView = await api().PluginSettings(id); } catch (e) { return toast(String(e), true); }
  const v = settingsView;
  const fields = v.schema.map((s) => field(s, v.values[s.key])).join("");
  $("#settings-form").innerHTML = `
    <h2>${esc(v.name)} settings</h2>
    <p class="note" style="margin:4px 0 6px">${v.live ? "Changes reach the running plugin as soon as you save." : "MagicQ is closed: the plugin gets these when it starts."}</p>
    <div id="settings-fields">${fields}</div>
    <menu style="display:flex;justify-content:space-between;padding:0;margin:16px 0 0">
      <button type="button" id="set-defaults">Reset to defaults</button>
      <span style="display:flex;gap:8px"><button type="button" id="set-cancel">Cancel</button><button type="button" class="primary" id="set-save">Save</button></span>
    </menu>`;
  $("#set-cancel").onclick = () => $("#settings").close();
  $("#set-save").onclick = () => saveSettings(false);
  $("#set-defaults").onclick = () => saveSettings(true);
  $("#settings-fields").oninput = $("#settings-fields").onchange = (e) => {
    const row = e.target.closest(".setting");
    if (!row) return;
    if (e.target.classList.contains("pick") && e.target.value === "__other") {
      row.querySelector(".other").style.display = "";
      row.querySelector(".other").focus();
    }
    row.classList.toggle("changed", JSON.stringify(readField(row)) !== JSON.stringify(v.values[row.dataset.key]));
  };
  $("#settings-fields").onclick = async (e) => {
    const b = e.target.closest(".choose-file");
    if (!b) return;
    const path = await api().ChooseFile("Choose a file");
    if (path) { const inp = b.parentElement.querySelector("input"); inp.value = path; inp.dispatchEvent(new Event("input", { bubbles: true })); }
  };
  $("#settings").showModal();
  // Fill device / MagicQ pickers (may take a moment).
  for (const row of document.querySelectorAll(".setting[data-list]")) fillChoices(row);
}

function field(s, value) {
  const head = `<div class="label">${esc(s.label || s.key)}</div>${s.help ? `<div class="help">${esc(s.help)}</div>` : ""}`;
  const attrs = `class="setting" data-key="${esc(s.key)}" data-type="${esc(s.type)}"`;
  switch (s.type) {
    case "toggle":
      return `<div ${attrs}>${head}<div class="control"><label class="switch"><input type="checkbox" ${value ? "checked" : ""}><span></span></label></div></div>`;
    case "number":
      return `<div ${attrs}>${head}<div class="control"><input type="number" value="${esc(value)}" ${s.min != null ? `min="${s.min}"` : ""} ${s.max != null ? `max="${s.max}"` : ""} step="${s.step ?? "any"}"></div></div>`;
    case "choice":
      return `<div ${attrs}>${head}<div class="control"><select>${(s.options || []).map((o) => {
        const val = typeof o === "object" ? o.value : o, label = typeof o === "object" ? o.label ?? o.value : o;
        return `<option data-v="${enc(val)}" ${JSON.stringify(val) === JSON.stringify(value) ? "selected" : ""}>${esc(label)}</option>`;
      }).join("")}</select></div></div>`;
    case "file":
      return `<div ${attrs}>${head}<div class="control"><div class="row-file"><input type="text" value="${esc(value)}"><button type="button" class="choose-file">Choose…</button></div></div></div>`;
    case "midi-input": case "midi-output": case "audio-input": case "playback": case "exec-grid":
      return `<div ${attrs} data-list="${esc(s.type)}">${head}<div class="control"><select class="pick"><option data-v="${enc(value)}" selected>${esc(value)} (loading…)</option></select>
        <input type="${s.type === "playback" || s.type === "exec-grid" ? "number" : "text"}" class="other" style="display:none" value="${esc(value)}" ${s.type === "exec-grid" ? 'min="1" max="100"' : s.type === "playback" ? 'min="1" max="10"' : ""}></div></div>`;
    default:
      return `<div ${attrs}>${head}<div class="control"><input type="text" value="${esc(value)}"></div></div>`;
  }
}

async function fillChoices(row) {
  const key = row.dataset.key, type = row.dataset.list, cur = settingsView.values[key];
  const sel = row.querySelector("select");
  let list = [];
  try { list = await api().SettingChoices(type); } catch (e) { /* offline or unavailable: keep current + other */ }
  const has = list.some((c) => JSON.stringify(c.value) === JSON.stringify(cur));
  const notHere = type.startsWith("midi") || type === "audio-input" ? "not connected"
    : !status?.connected && (type === "exec-grid" || type === "playback") ? "MagicQ closed" : type === "exec-grid" ? "empty" : "";
  sel.innerHTML = list.map((c) => `<option data-v="${enc(c.value)}" ${JSON.stringify(c.value) === JSON.stringify(cur) ? "selected" : ""}>${esc(c.label)}</option>`).join("")
    + (has ? "" : `<option data-v="${enc(cur)}" selected>${esc(type === "exec-grid" ? "Exec page " + cur : type === "playback" ? "Playback " + cur : cur)}${notHere ? ` (${notHere})` : ""}</option>`)
    + `<option value="__other">${type === "exec-grid" || type === "playback" ? "Other number…" : "Other name…"}</option>`;
}

function readField(row) {
  const type = row.dataset.type;
  if (type === "toggle") return row.querySelector("input").checked;
  if (type === "number") return row.querySelector("input").value === "" ? null : Number(row.querySelector("input").value);
  const sel = row.querySelector("select");
  if (sel) {
    if (sel.value === "__other") {
      const o = row.querySelector(".other").value;
      return type === "exec-grid" || type === "playback" ? Number(o) : o;
    }
    return JSON.parse(sel.selectedOptions[0].dataset.v);
  }
  return row.querySelector("input").value;
}

async function saveSettings(defaults) {
  const values = {};
  for (const row of document.querySelectorAll("#settings-fields .setting")) {
    const key = row.dataset.key, val = readField(row);
    if (defaults) values[key] = null;
    else if (JSON.stringify(val) !== JSON.stringify(settingsView.values[key])) values[key] = val;
  }
  if (!Object.keys(values).length) return $("#settings").close();
  try {
    settingsView = await api().SetPluginSettings(settingsView.id, values);
  } catch (e) { return toast(String(e), true); }
  $("#settings").close();
  toast(defaults ? "Settings reset to defaults" : settingsView.live ? "Saved: the plugin has the new settings" : "Saved");
}

// ---- install from GitHub ----
let pending = null; // preview token waiting for OK
function closeInstall() {
  if (pending) api().CancelPrepared(pending);
  pending = null;
  $("#install").close();
}
$("#install").addEventListener("cancel", (e) => { e.preventDefault(); closeInstall(); });

function openInstall(repo) {
  const d = $("#install");
  $("#install-body").innerHTML = `
    <h2>Install a plugin from GitHub</h2>
    <p class="note" style="margin:6px 0 0">The latest release of the repository is downloaded and checked. You see what it is and what it may do before anything is installed.</p>
    <form class="field" id="gh-form"><input id="gh-repo" placeholder="owner/repository or GitHub link" spellcheck="false" autocomplete="off" value="${esc(repo)}"><button class="primary" id="gh-get">Get</button></form>
    <div id="gh-out"></div>
    <menu style="display:flex;justify-content:flex-end;padding:0;margin:14px 0 0"><button id="gh-close">Cancel</button></menu>`;
  $("#gh-close").onclick = closeInstall;
  $("#gh-form").onsubmit = (e) => { e.preventDefault(); prepare($("#gh-repo").value); };
  if (!d.open) d.showModal();
  if (repo) prepare(repo); else $("#gh-repo").focus();
}

async function prepare(repo) {
  if (pending) { api().CancelPrepared(pending); pending = null; }
  $("#gh-get").disabled = true;
  $("#gh-out").innerHTML = `<div class="busy"><span class="spin"></span> Downloading the latest release…</div>`;
  let pv;
  try {
    pv = await api().PreparePlugin(repo);
  } catch (e) {
    $("#gh-out").innerHTML = `<div class="alert bad">${esc(e)}</div>`;
    $("#gh-get").disabled = false;
    return;
  }
  $("#gh-get").disabled = false;
  pending = pv.token;
  const kb = (n) => (n > 1048576 ? (n / 1048576).toFixed(1) + " MB" : Math.max(1, Math.round(n / 1024)) + " KB");
  const isUpdate = pv.installed !== "";
  const perms = pv.permissions.map((x) => `<div class="${pv.newPermissions?.includes(x) ? "new" : ""}">${pv.newPermissions?.includes(x) ? "＋ " : "• "}${esc(PERM[x] || x)} <span class="pid">${esc(x)}</span></div>`).join("");
  const warn = [];
  if (!pv.apiOk) warn.push(`<div class="alert bad">This plugin needs a newer magicplug (plugin API ${pv.api}). Update the Manager first.</div>`);
  if (pv.newPermissions?.length) warn.push(`<div class="alert">This version asks for more than the installed one: ${pv.newPermissions.map((x) => esc(PERM[x] || x)).join(", ")}.</div>`);
  if (pv.installedFrom && pv.installedFrom !== pv.repo) warn.push(`<div class="alert">The installed “${esc(pv.id)}” came from ${esc(pv.installedFrom)}; this would replace it with the one from ${esc(pv.repo)}.</div>`);
  if (pv.archived) warn.push(`<div class="alert">The repository is archived (no longer maintained).</div>`);
  const actions = !pv.apiOk ? "" : isUpdate && pv.running
    ? `<button id="gh-later">On next MagicQ start</button><button class="primary" id="gh-now">Update now</button>`
    : `<button class="primary" id="gh-now">${isUpdate ? "Update" : "Install"}</button>`;
  $("#install h2").textContent = isUpdate ? `Update ${pv.name}` : "Install a plugin from GitHub";
  $("#gh-out").innerHTML = `
    <div class="pv-head"><span class="name">${esc(pv.name)} <span class="ver">${esc(pv.version)}</span></span>${isUpdate ? `<span class="badge">installed: ${esc(pv.installed)}</span>` : ""}</div>
    <div class="desc" style="margin-top:4px">${esc(pv.description || pv.repoDescription)}</div>
    <div class="kv">
      <span class="k">Repository</span><span class="v"><a class="ghlink" style="color:var(--blue);cursor:pointer">${esc(pv.repo)}</a>${pv.stars ? ` · ★ ${pv.stars}` : ""}${pv.license ? ` · ${esc(pv.license)}` : ""}</span>
      <span class="k">Author</span><span class="v">${esc(pv.author || "—")}</span>
      <span class="k">Release</span><span class="v">${esc(pv.tag)}${pv.published ? " · " + esc(pv.published) : ""}</span>
      <span class="k">Download</span><span class="v">${esc(pv.asset)} · ${kb(pv.size)}</span>
      <span class="k">Checksum</span><span class="v">${pv.verified ? `<span class="ok-text">✓ matches the release's SHA256SUMS</span>` : `<span class="warn-text">no checksum published</span>`}<br><code style="font-size:10.5px">${esc(pv.sha256)}</code></span>
      <span class="k">Tested with</span><span class="v">${pv.magicq ? "MagicQ " + esc(pv.magicq) : "—"}</span>
      <span class="k">May</span><span class="v"><div class="perm-list">${perms}</div></span>
      ${pv.settings ? `<span class="k">Settings</span><span class="v">${pv.settings}</span>` : ""}
    </div>
    ${warn.join("")}
    ${pv.releaseNotes ? `<div class="k note" style="margin:0 0 4px">Release notes</div><div class="notes">${esc(pv.releaseNotes)}</div>` : ""}
    <p class="note" style="margin:12px 0 0">Plugins are programs that run on this Mac with your user's rights. Only install plugins from people you trust.</p>`;
  $("#install menu").innerHTML = `<button id="gh-close">Cancel</button>${actions}`;
  $("#gh-close").onclick = closeInstall;
  $(".ghlink").onclick = () => api().OpenURL(pv.repoUrl || "https://github.com/" + pv.repo);
  const go = async (when) => {
    const token = pending;
    pending = null;
    $("#install").close();
    await run(() => api().InstallPrepared(token, when), when === "later" ? `${pv.name} ${pv.version} installs at the next MagicQ start` : `${pv.name} ${pv.version} installed`);
    refreshPlugins();
  };
  $("#gh-now") && ($("#gh-now").onclick = () => go("now"));
  $("#gh-later") && ($("#gh-later").onclick = () => go("later"));
}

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
  managerVersion = await api().Version();
  status = await api().Status();
  await refreshPlugins();
  if (!status.installed) show("setup");
  window.runtime.EventsOn("status", (s) => { status = s; renderStatus(); renderPlugins(); });
  window.runtime.EventsOn("plugins", () => refreshPlugins());
  window.runtime.EventsOn("open", handleOpen);
  window.runtime.EventsOn("manager-update", (u) => { managerUpdate = u; renderStatus(); });
  handleOpen(await api().TakeLaunchRequest());
}

// MagicQ's magicplug menu: "Settings…" of a plugin, or just "Open Plugin Manager…".
function handleOpen(req) {
  if (!req?.settings) return;
  show("plugins");
  if ($("#settings").open) $("#settings").close();
  openSettings(req.settings);
}
window.addEventListener("load", () => {
  const wait = () => (window.go?.main?.App && window.runtime ? init() : setTimeout(wait, 20));
  wait();
});
