// Timeline UI. Times are MagicQ hundredths (h*360000 + m*6000 + s*100 + ff), delay/fade are seconds.
// MagicQ is the source of truth: every edit is one API call, and the view re-reads the stack afterwards.
'use strict';

const $ = (id) => document.getElementById(id);
const MARQUEE = $('marquee'); // kept across lane redraws
const S = {
  pb: +(localStorage.getItem('timeline.pb') || 1),
  steps: [],          // from stack.steps
  tracks: [],         // from stack.tracks (read-only TC Track rows)
  opts: null,         // from stack.timecode.get
  tc: null,           // {value, stopped} of the selected playback, null when it isn't active
  cursor: 0,          // playhead while the playback is off: where Play/Go will start from
  scrub: null,        // {t, sending, pending} while the playhead is dragged
  pxPerSec: 40,
  sel: new Set(),     // selected step indexes
  drag: null,
  undo: [], redo: [],
  signature: '',
};

// ---------- API ----------
async function call(method, params) {
  const r = await fetch('/api/call', {
    method: 'POST', headers: {'Content-Type': 'application/json', 'X-Timeline': '1'},
    body: JSON.stringify({method, params}),
  });
  const j = await r.json().catch(() => ({error: r.statusText}));
  if (!r.ok || j.error) throw new Error(j.error || r.statusText);
  return j;
}
let toastTimer;
function toast(msg, info) {
  const t = $('toast');
  t.textContent = msg;
  t.className = info ? 'info' : '';
  t.style.display = 'block';
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => (t.style.display = 'none'), 3500);
}
async function safe(fn) {
  try { return await fn(); } catch (e) { toast(e.message); await load(); }
}

// ---------- time ----------
function fmt(v) {
  const neg = v < 0; v = Math.abs(Math.round(v));
  const h = Math.floor(v / 360000), m = Math.floor(v / 6000) % 60, s = Math.floor(v / 100) % 60, f = v % 100;
  const p = (n) => String(n).padStart(2, '0');
  return (neg ? '-' : '') + p(h) + ':' + p(m) + ':' + p(s) + '.' + p(f);
}
function parseTime(str) { // "1:02.5", "62.5", "00:01:02.50" → hundredths
  str = str.trim().replace(/\//g, ':');
  if (!str) return null;
  const neg = str.startsWith('-'); if (neg) str = str.slice(1);
  const parts = str.split(':');
  if (parts.length > 3 || parts.some((x) => x === '' || isNaN(+x))) return null;
  let secs = 0;
  for (const x of parts) secs = secs * 60 + +x;
  return Math.round(secs * 100) * (neg ? -1 : 1);
}
const CLIP_H = 54; // .clip height: lane 64 px - 10
const headTime = () => (S.scrub ? S.scrub.t : S.tc ? S.tc.value : S.cursor);
const x2t = (x) => (x / S.pxPerSec) * 100;
const t2x = (t) => (t / 100) * S.pxPerSec;

// ---------- model ----------
const tcSteps = () => S.steps.filter((s) => s.halt === 'timecode');
const stepAt = (i) => S.steps.find((s) => s.index === i);
const tcOf = (s) => (s.timecode ? s.timecode.value : null);
const sharedQ = new Map(); // Q → number of steps in this stack using it (cues are shared by Q)

async function load() {
  const pb = S.pb;
  const [st, opts, tcs, tr] = await Promise.all([
    call('stack.steps', {playback: pb}).catch(() => ({steps: []})),
    call('stack.timecode.get', {playback: pb}).catch(() => null),
    call('timecode.get').catch(() => ({playbacks: []})),
    call('stack.tracks', {playback: pb}).catch(() => ({tracks: []})),
  ]);
  S.tracks = tr.tracks || [];
  if (pb !== S.pb) return;
  S.steps = (st.steps || []).map((s) => ({delay: 0, fade: 0, ...s}));
  S.opts = opts;
  const p = (tcs.playbacks || []).find((x) => x.playback === pb);
  S.tc = p ? {value: p.value, stopped: p.stopped} : null;
  if (S.tc) S.cursor = Math.max(0, Math.round(S.tc.value));
  // Undo entries refer to step indexes: forget them when the stack's structure changed under us.
  const sig = S.steps.map((s) => s.q).join(',');
  if (sig !== S.signature) { S.undo = []; S.redo = []; S.signature = sig; }
  sharedQ.clear();
  for (const s of S.steps) sharedQ.set(s.q, (sharedQ.get(s.q) || 0) + 1);
  for (const i of S.sel) { const s = stepAt(i); if (!s || s.halt !== 'timecode') S.sel.delete(i); }
  render();
}
const reloadSoon = (() => { let t; return () => { clearTimeout(t); t = setTimeout(() => load(), 120); }; })();

// ---------- undoable edits ----------
// An edit is a list of [method, params] for redo and for undo.
async function apply(label, redo, undo) {
  for (const [m, p] of redo) await call(m, p);
  S.undo.push({label, redo, undo}); S.redo = [];
  await load();
}
async function undoRedo(from, to, which) {
  const e = from.pop(); if (!e) return;
  await safe(async () => {
    for (const [m, p] of e[which]) await call(m, p);
    to.push(e);
    toast((which === 'undo' ? 'Undo: ' : 'Redo: ') + e.label, true);
    await load();
  });
}
function setTimecodes(label, changes) { // changes: [{index, from, to}] with null = off the timeline
  const pb = S.pb;
  return safe(() => apply(label,
    [['stack.steps.timecode', {playback: pb, steps: changes.map((c) => ({index: c.index, timecode: c.to}))}]],
    [['stack.steps.timecode', {playback: pb, steps: changes.map((c) => ({index: c.index, timecode: c.from}))}]]));
}
function setTimes(label, items) { // items: [{s, change: {delay?, fade?}}], one edit
  const pb = S.pb;
  const before = items.map(({s, change}) => {
    const b = {index: s.index};
    for (const k of Object.keys(change)) b[k] = s[k];
    return b;
  });
  return safe(() => apply(label,
    [['stack.steps.times', {playback: pb, steps: items.map(({s, change}) => ({index: s.index, ...change}))}]],
    [['stack.steps.times', {playback: pb, steps: before}]]));
}
const selected = () => tcSteps().filter((s) => S.sel.has(s.index)); // in stack order
const cueNames = (list) => (list.length === 1 ? `cue ${list[0].cue}` : `${list.length} cues`);
function setLoop(label, change) { // change: {loop?, loopIn?, loopOut?}
  const pb = S.pb, o = S.opts, before = {};
  for (const k of Object.keys(change)) before[k] = k === 'loop' ? o.loop : o[k].value;
  return safe(() => apply(label, [['stack.timecode.set', {playback: pb, ...change}]],
    [['stack.timecode.set', {playback: pb, ...before}]]));
}

// ---------- rendering ----------
function totalLength() {
  let end = 0;
  for (const s of tcSteps()) end = Math.max(end, tcOf(s) + (s.delay + s.fade) * 100);
  for (const t of S.tracks) for (const s of t.steps) end = Math.max(end, s.time + (s.duration || 0) * 100);
  if (S.opts && S.opts.loopOut) end = Math.max(end, S.opts.loopOut.value);
  end = Math.max(end, headTime());
  return end;
}
function render() {
  const scroll = $('scroll');
  const width = Math.max(scroll.clientWidth, t2x(totalLength() + 3000) + 200);
  $('content').style.width = width + 'px';
  renderRuler(width);
  renderLane(width);
  renderTracks();
  renderLoop();
  renderPlayhead();
  renderInspector();
  renderOff();
  const n = tcSteps().length;
  $('stackinfo').textContent = S.steps.length ? `${S.steps.length} cues · ${n} on timecode` : 'no cue stack';
  $('undo').disabled = !S.undo.length; $('redo').disabled = !S.redo.length;
  $('undo').title = S.undo.length ? 'Undo ' + S.undo.at(-1).label + ' (⌘Z)' : 'Undo (⌘Z)';
  $('redo').title = S.redo.length ? 'Redo ' + S.redo.at(-1).label + ' (⇧⌘Z)' : 'Redo (⇧⌘Z)';
}
function tickStep() { // seconds between labelled ticks, ~ every 90 px
  for (const s of [0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600]) if (s * S.pxPerSec >= 90) return s;
  return 1200;
}
function renderRuler(width) {
  const r = $('ruler'), loop = $('loop');
  r.replaceChildren(loop);
  const major = tickStep(), minor = major / 5;
  $('content').style.setProperty('--grid', major * S.pxPerSec + 'px');
  const frag = document.createDocumentFragment();
  for (let i = 0; i * minor * S.pxPerSec < width; i++) {
    const x = i * minor * S.pxPerSec, isMajor = i % 5 === 0;
    const t = document.createElement('div');
    t.className = 'tick' + (isMajor ? ' major' : '');
    t.style.left = x + 'px';
    frag.append(t);
    if (isMajor) {
      const l = document.createElement('div');
      l.className = 'lbl'; l.style.left = x + 'px';
      const v = Math.round(i * minor * 100);
      l.textContent = fmt(v).replace(/^00:/, '').replace(/\.00$/, '');
      frag.append(l);
    }
  }
  r.append(frag);
}
function renderLane(width) {
  const lane = $('lane');
  lane.replaceChildren(MARQUEE);
  const tcs = tcSteps();
  tcs.forEach((s, i) => {
    const start = tcOf(s);
    const next = tcs[i + 1];
    const end = next ? tcOf(next) : Math.max(start + (s.delay + s.fade) * 100 + 500, S.opts && S.opts.loopOut ? S.opts.loopOut.value : 0);
    const x = t2x(start), w = Math.max(6, t2x(end) - x);
    const el = document.createElement('div');
    el.className = 'clip' + (S.sel.has(s.index) ? ' sel' : '') + (s.ignoreTimecode ? ' ignored' : '')
      + (S.drag && S.drag.indexes && S.drag.indexes.includes(s.index) ? ' dragging' : '');
    el.style.left = x + 'px'; el.style.width = w + 'px';
    el.dataset.index = s.index;
    // fade ramp: flat until delay, rising over fade
    const dx = t2x(s.delay * 100), fx = t2x((s.delay + s.fade) * 100);
    el.innerHTML =
      `<svg><polygon points="${dx},${CLIP_H} ${fx},0 ${fx},${CLIP_H}" fill="rgba(255,255,255,.16)"/>` +
      `<line x1="${dx}" y1="${CLIP_H}" x2="${fx}" y2="0" stroke="rgba(255,255,255,.55)" stroke-width="1"/></svg>` +
      `<div class="name"></div><div class="meta"></div>` + (next ? '' : '<div class="tail"></div>') +
      `<div class="fh" title="Fade ${s.fade}s · drag" style="left:${Math.min(fx, w - 6)}px">◆</div>`;
    el.querySelector('.name').textContent = `${s.cue}  ${s.text || ''}`;
    el.querySelector('.meta').textContent = `${fmt(start)}  ·  Q${s.q}  ·  ${s.delay ? 'd' + s.delay + ' ' : ''}f${s.fade}`
      + (s.ignoreTimecode ? '  ·  ignore TC' : '');
    el.title = `Cue ${s.cue} ${s.text || ''}\nTime ${fmt(start)}\nDelay ${s.delay}s, fade ${s.fade}s\nQ${s.q}`;
    lane.append(el);
  });
}
// MagicQ's Timeline Editor shows a TC Track as one row per thing it drives ("Track 1 · CS5 (P1 PB4)").
function trackRows() {
  const rows = [];
  for (const t of S.tracks) {
    const byTarget = new Map();
    for (const s of t.steps) {
      const key = s.playback ? `P${s.page} PB${s.playback}` : s.stack ? `CS${s.stack}` : `type 0x${s.type.toString(16)}`;
      if (!byTarget.has(key)) byTarget.set(key, []);
      byTarget.get(key).push(s);
    }
    for (const [target, steps] of byTarget) rows.push({track: t, target, steps, pb: steps[0].playback || 999});
  }
  return rows.sort((a, b) => a.track.track - b.track.track || a.pb - b.pb); // as MagicQ orders them
}
function renderTracks() {
  const heads = $('track-heads'), box = $('tracks');
  heads.replaceChildren(); box.replaceChildren();
  for (const r of trackRows()) {
    const h = document.createElement('div');
    h.className = 'head trow-head' + (r.track.muted ? ' muted' : '');
    h.innerHTML = '<b></b><span></span>';
    h.firstChild.textContent = `Track ${r.track.track}`;
    h.lastChild.textContent = r.target;
    h.title = `${r.track.name} (macro ${r.track.macro})${r.track.offset ? ', offset ' + fmt(r.track.offset) : ''}`
      + (r.track.muted ? ', muted' : '') + '\nRead-only: edit TC Tracks in MagicQ for now';
    heads.append(h);
    const row = document.createElement('div');
    row.className = 'trow' + (r.track.muted ? ' muted' : '');
    r.steps.forEach((s, i) => {
      const x = t2x(s.time), w = Math.max(3, t2x((s.duration || 0) * 100));
      const room = i + 1 < r.steps.length ? t2x(r.steps[i + 1].time) - x - 4 : Infinity; // up to the next item
      const it = document.createElement('div');
      it.className = 'titem' + (s.action === 1 ? ' flash' : '');
      it.style.left = x + 'px'; it.style.width = w + 'px';
      if (s.level != null) {
        const l = document.createElement('div');
        l.className = 'lvl'; l.style.height = s.level + '%';
        it.append(l);
      }
      it.title = `S${s.step} ${s.label}  ${r.target}\n${fmt(s.time)}` + (s.duration ? `  ·  ${s.duration}s` : '')
        + (s.level != null ? `  ·  level ${s.level}%` : '');
      const lab = document.createElement('div');
      lab.className = 'tlabel'; lab.style.left = x + 2 + 'px';
      lab.textContent = `S${s.step} ${s.label}`;
      if (room !== Infinity) lab.style.maxWidth = Math.max(0, room) + 'px';
      if (room < 16) lab.style.display = 'none'; // too tight: the tooltip still has it
      row.append(it, lab);
    });
    box.append(row);
  }
}
function renderLoop() {
  const l = $('loop'), o = S.opts;
  if (!o || !o.loopOut || !o.loopOut.value) { l.style.display = 'none'; }
  else {
    l.style.display = 'block';
    l.style.left = t2x(o.loopIn.value) + 'px';
    l.style.width = Math.max(4, t2x(o.loopOut.value - o.loopIn.value)) + 'px';
    l.classList.toggle('on', !!o.loop);
  }
  $('loopBtn').classList.toggle('on', !!(o && o.loop));
  $('loopBtn').disabled = !o;
}
function renderPlayhead() {
  const ph = $('playhead'), tc = $('tc'), play = $('tPlay');
  const t = headTime();
  ph.style.display = 'block';
  ph.classList.toggle('off', !S.tc);
  ph.style.left = t2x(t) + 'px';
  tc.textContent = fmt(t);
  tc.classList.toggle('stopped', !S.tc || S.tc.stopped);
  tc.title = S.tc ? '' : 'The playback is off: Play or Go starts it from here';
  play.textContent = S.tc && !S.tc.stopped ? '❚❚' : '▶';
}
function followPlayhead() {
  if (!S.tc || S.tc.stopped || S.drag || S.scrub) return;
  const sc = $('scroll'), x = t2x(S.tc.value);
  if (x > sc.scrollLeft + sc.clientWidth - 60 || x < sc.scrollLeft) sc.scrollLeft = Math.max(0, x - 80);
}
function renderInspector() {
  const sel = selected(), s = sel[0];
  $('insp').hidden = !s; $('insp-empty').hidden = !!s;
  if (!s) return;
  $('i-title').textContent = sel.length === 1 ? `Cue ${s.cue} ${s.text || ''}  (Q${s.q})`
    : `${sel.length} cues: ${sel.map((x) => x.cue).join(', ')}`;
  $('i-time-label').firstChild.textContent = sel.length === 1 ? 'Time ' : 'Start ';
  const same = (k) => (sel.every((x) => x[k] === s[k]) ? s[k] : '');
  const active = document.activeElement;
  if (active !== $('i-time')) $('i-time').value = fmt(tcOf(s));
  if (active !== $('i-delay')) { $('i-delay').value = same('delay'); $('i-delay').placeholder = 'mixed'; }
  if (active !== $('i-fade')) { $('i-fade').value = same('fade'); $('i-fade').placeholder = 'mixed'; }
  const shared = [...new Set(sel.map((x) => x.q))].filter((q) => (sharedQ.get(q) || 0) > 1);
  $('i-shared').hidden = !shared.length;
  $('i-shared').textContent = shared.map((q) => `Q${q}`).join(', ')
    + ` ${shared.length === 1 ? 'is' : 'are'} used by more steps of this stack: delay and fade change them all.`;
  $('i-remove').textContent = sel.length === 1 ? 'Remove from timeline' : `Remove ${sel.length} cues from timeline`;
}
function renderOff() {
  const list = $('offlist');
  list.replaceChildren();
  const off = S.steps.filter((s) => s.halt !== 'timecode');
  if (!off.length) { list.innerHTML = '<div class="dim">All cues are on timecode.</div>'; return; }
  for (const s of off) {
    const row = document.createElement('div');
    row.className = 'off';
    const name = document.createElement('span');
    name.textContent = `${s.cue}  ${s.text || ''}`;
    name.title = `Halt: ${s.halt}${s.follow ? ', follow' : ''}`;
    const b = document.createElement('button');
    b.textContent = 'At playhead';
    b.title = 'Put this cue on the timeline at the playhead';
    b.onclick = () => setTimecodes(`place cue ${s.cue}`, [{index: s.index, from: null, to: Math.max(0, Math.round(headTime()))}]);
    row.append(name, b);
    list.append(row);
  }
}

// ---------- dragging ----------
function snap(t, ev, exclude) {
  if (ev.altKey) return Math.round(t);
  const near = 8 / S.pxPerSec * 100; // 8 px
  const targets = [0];
  if (!S.scrub) targets.push(headTime()); // cues snap to the playhead

  for (const s of tcSteps()) if (!exclude.includes(s.index)) targets.push(tcOf(s));
  if (S.opts && S.opts.loopOut && S.opts.loopOut.value) targets.push(S.opts.loopIn.value, S.opts.loopOut.value);
  for (const x of targets) if (Math.abs(x - t) <= near) return x;
  const grid = S.pxPerSec >= 80 ? 5 : S.pxPerSec >= 20 ? 10 : 50; // hundredths
  return Math.round(t / grid) * grid;
}
// Moving a set of Tc steps by one delta keeps their own order; the limits come from the nearest steps that
// don't move (MagicQ refuses Tc steps out of stack order).
function moveLimits(moved) {
  const tcs = tcSteps(), ids = new Set(moved.map((m) => m.index));
  let min = -Infinity, max = Infinity;
  tcs.forEach((s, i) => {
    if (!ids.has(s.index)) return;
    min = Math.max(min, -tcOf(s)); // not before 0
    const p = tcs[i - 1], n = tcs[i + 1];
    if (p && !ids.has(p.index)) min = Math.max(min, tcOf(p) + 1 - tcOf(s));
    if (n && !ids.has(n.index)) max = Math.min(max, tcOf(n) - 1 - tcOf(s));
  });
  return {min, max};
}
$('lane').addEventListener('pointerdown', (ev) => {
  const clip = ev.target.closest('.clip');
  const mod = ev.metaKey || ev.ctrlKey;
  if (!clip) { marquee(ev, mod); return; }
  const s = stepAt(+clip.dataset.index);
  if (mod) { // toggle, no drag
    if (S.sel.has(s.index)) S.sel.delete(s.index); else S.sel.add(s.index);
    render(); return;
  }
  const wasSelected = S.sel.has(s.index);
  if (!wasSelected) S.sel = new Set([s.index]);
  const tcs = tcSteps(), sel = selected();
  if (ev.target.classList.contains('fh')) {
    S.drag = {kind: 'fade', s, x0: ev.clientX, orig: sel.map((m) => ({index: m.index, fade: m.fade})), wasSelected};
  } else {
    const ripple = ev.shiftKey;
    const moved = ripple ? tcs.slice(tcs.indexOf(sel[0])) : sel;
    S.drag = {
      kind: 'move', s, x0: ev.clientX, ripple, wasSelected, indexes: moved.map((m) => m.index),
      grab: tcOf(s), orig: moved.map((m) => ({index: m.index, t: tcOf(m)})), ...moveLimits(moved),
    };
  }
  clip.setPointerCapture(ev.pointerId);
  render();
});
window.addEventListener('pointermove', (ev) => {
  const d = S.drag; if (!d) return;
  const dt = x2t(ev.clientX - d.x0);
  if (Math.abs(ev.clientX - d.x0) > 2) d.moved = true;
  if (d.kind === 'fade') {
    const f0 = d.orig.find((o) => o.index === d.s.index).fade;
    let f = f0 + dt / 100;
    f = ev.altKey ? +f.toFixed(2) : Math.round(f * 20) / 20; // 0.05 s steps on the grabbed cue
    d.delta = Math.max(f, 0) - f0;
    d.delta = Math.max(d.delta, -Math.min(...d.orig.map((o) => o.fade))); // no fade below 0
    for (const o of d.orig) stepAt(o.index).fade = +(o.fade + d.delta).toFixed(2);
  } else {
    let delta = snap(d.grab + dt, ev, d.indexes) - d.grab; // snap the grabbed cue
    d.delta = Math.min(d.max, Math.max(d.min, delta));
    for (const o of d.orig) stepAt(o.index).timecode = {value: o.t + d.delta};
  }
  renderLane(parseFloat($('content').style.width));
  renderInspector();
});
window.addEventListener('pointerup', () => {
  const d = S.drag; if (!d) return;
  S.drag = null;
  if (!d.moved) { // a plain click on a selected cue selects just that one
    if (d.wasSelected) S.sel = new Set([d.s.index]);
    for (const o of d.orig) Object.assign(stepAt(o.index), d.kind === 'fade' ? {fade: o.fade} : {timecode: {value: o.t}});
    render(); return;
  }
  if (d.kind === 'fade') {
    const items = d.orig.map((o) => { const st = stepAt(o.index), to = st.fade; st.fade = o.fade; return {s: st, change: {fade: to}}; })
      .filter((it) => it.change.fade !== it.s.fade);
    if (items.length) setTimes(`fade of ${cueNames(items.map((it) => it.s))}`, items); else render();
  } else if (d.delta) {
    const moved = d.orig.map((o) => stepAt(o.index));
    setTimecodes(d.ripple ? `ripple from cue ${moved[0].cue}` : `move ${cueNames(moved)}`,
      d.orig.map((o) => ({index: o.index, from: o.t, to: o.t + d.delta})));
  } else render();
});
// Drag on an empty part of the row: select the cues the box touches (⌘ adds to the selection).
function marquee(ev, add) {
  const lane = $('lane'), rect = lane.getBoundingClientRect(), box = MARQUEE;
  const x0 = ev.clientX - rect.left, base = add ? new Set(S.sel) : new Set();
  let moved = false;
  const move = (e) => {
    const x1 = e.clientX - rect.left;
    if (Math.abs(x1 - x0) > 2) moved = true;
    const l = Math.min(x0, x1), r = Math.max(x0, x1);
    Object.assign(box.style, {display: 'block', left: l + 'px', width: r - l + 'px'});
    S.sel = new Set(base);
    for (const c of lane.querySelectorAll('.clip')) {
      const cl = c.offsetLeft, cr = cl + c.offsetWidth;
      if (cr >= l && cl <= r) S.sel.add(+c.dataset.index);
    }
    renderLane(parseFloat($('content').style.width));
  };
  const up = () => {
    window.removeEventListener('pointermove', move); window.removeEventListener('pointerup', up);
    box.style.display = 'none';
    if (!moved && !add) S.sel = new Set();
    render();
  };
  window.addEventListener('pointermove', move); window.addEventListener('pointerup', up);
}

// Ruler: click/drag to scrub the playhead; drag the loop range or its edges.
$('ruler').addEventListener('pointerdown', (ev) => {
  const rect = $('content').getBoundingClientRect();
  const t = Math.max(0, Math.round(x2t(ev.clientX - rect.left)));
  if (ev.target.closest('#loop')) {
    const o = S.opts, edge = ev.target.classList.contains('in') ? 'in' : ev.target.classList.contains('out') ? 'out' : 'both';
    const st = {edge, x0: ev.clientX, in0: o.loopIn.value, out0: o.loopOut.value};
    const move = (e) => {
      const dt = Math.round(x2t(e.clientX - st.x0));
      if (edge !== 'out') o.loopIn = {value: Math.max(0, st.in0 + dt)};
      if (edge !== 'in') o.loopOut = {value: Math.max(1, st.out0 + (edge === 'both' ? o.loopIn.value - st.in0 : dt))};
      if (o.loopOut.value <= o.loopIn.value) o.loopOut = {value: o.loopIn.value + 1};
      renderLoop();
    };
    const up = () => {
      window.removeEventListener('pointermove', move); window.removeEventListener('pointerup', up);
      const ch = {};
      if (o.loopIn.value !== st.in0) ch.loopIn = o.loopIn.value;
      if (o.loopOut.value !== st.out0) ch.loopOut = o.loopOut.value;
      o.loopIn = {value: st.in0}; o.loopOut = {value: st.out0};
      if (Object.keys(ch).length) setLoop('loop range', ch); else render();
    };
    window.addEventListener('pointermove', move); window.addEventListener('pointerup', up);
    return;
  }
  if (ev.shiftKey) { // shift-drag on the ruler draws a new loop range
    const t0 = t;
    const move = (e) => {
      const t1 = Math.max(0, Math.round(x2t(e.clientX - rect.left)));
      S.opts.loopIn = {value: Math.min(t0, t1)}; S.opts.loopOut = {value: Math.max(t0, t1) || 1};
      renderLoop();
    };
    const before = {in: S.opts.loopIn.value, out: S.opts.loopOut.value};
    const up = () => {
      window.removeEventListener('pointermove', move); window.removeEventListener('pointerup', up);
      const ch = {loopIn: S.opts.loopIn.value, loopOut: S.opts.loopOut.value};
      S.opts.loopIn = {value: before.in}; S.opts.loopOut = {value: before.out};
      if (ch.loopOut > ch.loopIn) setLoop('loop range', ch); else render();
    };
    window.addEventListener('pointermove', move); window.addEventListener('pointerup', up);
    return;
  }
  scrub(ev);
});
$('playhead').addEventListener('pointerdown', (ev) => { ev.stopPropagation(); scrub(ev); });
// Drag the playhead (from the ruler or its cap). During the drag only the page's playhead moves, and a running
// timecode is paused; on release the timecode is set once and a paused-for-the-drag timecode resumes.
// While the playback is off, only the local cursor moves.
function scrub(ev) {
  const rect = $('content').getBoundingClientRect();
  const at = (e) => Math.max(0, snap(x2t(e.clientX - rect.left), e, []));
  const sc = S.scrub = {t: at(ev), resume: !!(S.tc && !S.tc.stopped)};
  const pausing = sc.resume ? call('playback.timecode.pause', {playback: S.pb}).catch((e) => toast(e.message)) : null;
  const move = (e) => { sc.t = at(e); renderPlayhead(); };
  const up = async (e) => {
    window.removeEventListener('pointermove', move); window.removeEventListener('pointerup', up);
    sc.t = at(e);
    renderPlayhead();
    if (S.tc) {
      await pausing;
      try {
        await call('playback.timecode.set', {playback: S.pb, value: Math.round(sc.t)});
        S.tc.value = sc.t;
        if (sc.resume) await call('playback.timecode.play', {playback: S.pb});
      } catch (err) { toast(err.message); }
    } else S.cursor = Math.round(sc.t);
    S.scrub = null;
    renderPlayhead();
  };
  window.addEventListener('pointermove', move); window.addEventListener('pointerup', up);
  renderPlayhead();
}
function jump(t) {
  if (!S.tc) { S.cursor = t; renderPlayhead(); return; }
  safe(() => call('playback.timecode.set', {playback: S.pb, value: t}));
}
// Start the playback (Go) and, if the cursor isn't at 0, move its fresh timecode there.
async function start(paused) {
  const t = S.cursor;
  await call('playback.go', {playback: S.pb});
  if (t <= 0 && !paused) return;
  for (let i = 0; i < 20; i++) { // activation reaches the stack on MagicQ's next frame
    try {
      await call('playback.timecode.set', {playback: S.pb, value: t});
      if (paused) await call('playback.timecode.pause', {playback: S.pb});
      return;
    } catch (e) {
      if (i === 19) throw e;
      await new Promise((r) => setTimeout(r, 50));
    }
  }
}

// ---------- inspector ----------
function inspectorCommit(field) {
  const sel = selected(); if (!sel.length) return;
  if (field === 'time') { // moves the selection so its first cue starts there
    const t = parseTime($('i-time').value);
    if (t == null || t < 0) { toast('Time as 1:02.50, 62.5 or 00:01:02.50'); renderInspector(); return; }
    const delta = t - tcOf(sel[0]);
    if (delta) setTimecodes(`move ${cueNames(sel)}`, sel.map((x) => ({index: x.index, from: tcOf(x), to: tcOf(x) + delta})));
  } else {
    const raw = $('i-' + field).value;
    if (raw === '') { renderInspector(); return; } // "mixed" left alone
    const v = +raw;
    if (!(v >= 0 && v <= 1900)) { toast('0 to 1900 seconds'); renderInspector(); return; }
    const items = sel.filter((x) => x[field] !== v).map((x) => ({s: x, change: {[field]: v}}));
    if (items.length) setTimes(`${field} of ${cueNames(sel)}`, items);
  }
}
for (const f of ['time', 'delay', 'fade']) {
  const el = $('i-' + f);
  el.addEventListener('change', () => inspectorCommit(f));
  el.addEventListener('keydown', (e) => { if (e.key === 'Enter' || e.key === 'Escape') { e.preventDefault(); el.blur(); } e.stopPropagation(); });
}
$('i-remove').onclick = () => removeSelected();
function removeSelected() {
  const sel = selected(); if (!sel.length) return;
  setTimecodes(`remove ${cueNames(sel)}`, sel.map((x) => ({index: x.index, from: tcOf(x), to: null})));
  S.sel = new Set();
}

// ---------- transport, zoom, keys ----------
// Working on the timeline takes the focus out of an inspector field, so the shortcuts apply again
// (a field commits on blur).
$('timeline').addEventListener('pointerdown', () => {
  const a = document.activeElement;
  if (a && (a.tagName === 'INPUT' || a.tagName === 'SELECT')) a.blur();
}, true);
$('tPlay').onclick = () => {
  if (!S.tc) return safe(() => start(false));
  safe(() => call(S.tc.stopped ? 'playback.timecode.play' : 'playback.timecode.pause', {playback: S.pb}));
};
$('tStart').onclick = () => jump(S.opts && S.opts.loop && S.opts.loopOut.value ? S.opts.loopIn.value : 0);
$('tGo').onclick = () => safe(() => (S.tc ? call('playback.go', {playback: S.pb}) : start(false)));
$('tRelease').onclick = () => safe(() => call('playback.release', {playback: S.pb}));
$('loopBtn').onclick = () => {
  const o = S.opts; if (!o) return;
  if (!o.loop && !o.loopOut.value) { toast('Shift-drag on the ruler to draw a loop range first.', true); return; }
  setLoop(o.loop ? 'loop off' : 'loop on', {loop: !o.loop});
};
$('undo').onclick = () => undoRedo(S.undo, S.redo, 'undo');
$('redo').onclick = () => undoRedo(S.redo, S.undo, 'redo');
function zoom(f, anchorX) {
  const sc = $('scroll');
  const ax = anchorX ?? sc.clientWidth / 2, t = x2t(sc.scrollLeft + ax);
  S.pxPerSec = Math.min(800, Math.max(1, S.pxPerSec * f));
  render();
  sc.scrollLeft = t2x(t) - ax;
}
$('zoomIn').onclick = () => zoom(1.5);
$('zoomOut').onclick = () => zoom(1 / 1.5);
$('zoomFit').onclick = () => {
  const len = Math.max(1000, totalLength() + 200);
  S.pxPerSec = Math.max(1, ($('scroll').clientWidth - 40) / (len / 100));
  render(); $('scroll').scrollLeft = 0;
};
$('scroll').addEventListener('wheel', (e) => {
  if (!e.ctrlKey && !e.metaKey) return;
  e.preventDefault();
  zoom(Math.exp(-e.deltaY / 200), e.clientX - $('scroll').getBoundingClientRect().left);
}, {passive: false});
document.addEventListener('keydown', (e) => {
  if (e.target.tagName === 'INPUT' || e.target.tagName === 'SELECT') return;
  const mod = e.metaKey || e.ctrlKey;
  if (mod && e.key.toLowerCase() === 'z') { e.preventDefault(); e.shiftKey ? $('redo').onclick() : $('undo').onclick(); }
  else if (e.key === ' ') { e.preventDefault(); $('tPlay').onclick(); }
  else if (e.key === 'Home') $('tStart').onclick();
  else if (e.key === 'Backspace' || e.key === 'Delete') removeSelected();
  else if (mod && e.key.toLowerCase() === 'a') { e.preventDefault(); S.sel = new Set(tcSteps().map((x) => x.index)); render(); }
  else if (e.key === 'Escape') { S.sel = new Set(); render(); }
  else if (e.key === '+' || e.key === '=') zoom(1.5);
  else if (e.key === '-') zoom(1 / 1.5);
  else if (e.key === 'f') $('zoomFit').onclick();
});

// ---------- playback picker and events ----------
const pbSel = $('pb');
for (let i = 1; i <= 10; i++) pbSel.add(new Option('PB' + i, i));
pbSel.value = S.pb;
pbSel.onchange = () => {
  S.pb = +pbSel.value; localStorage.setItem('timeline.pb', S.pb);
  S.sel = new Set(); S.undo = []; S.redo = []; S.signature = '';
  load().then(() => $('zoomFit').onclick());
};
window.addEventListener('resize', () => render());
window.addEventListener('focus', () => load()); // e.g. after recording a TC Track in MagicQ

function connect() {
  const es = new EventSource('/api/events');
  es.onopen = () => load();
  es.onmessage = (m) => {
    const {event, data} = JSON.parse(m.data);
    if (event === 'cues.changed') { reloadSoon(); return; }
    if (data.playback !== S.pb) return;
    if (event === 'playback.timecode') {
      const was = S.tc;
      S.tc = {value: data.value, stopped: data.stopped};
      if (S.scrub) return; // the dragged position wins until the drag ends
      if (!was || t2x(data.value) > parseFloat($('content').style.width) - 100) render(); else renderPlayhead();
      followPlayhead();
    } else if (event === 'playback.released') { if (S.tc) S.cursor = Math.max(0, Math.round(S.tc.value)); S.tc = null; renderPlayhead(); }
    else if (event === 'stack.changed') reloadSoon();
  };
  es.onerror = () => { $('tc').textContent = 'offline'; };
}
load().then(() => $('zoomFit').onclick());
connect();
