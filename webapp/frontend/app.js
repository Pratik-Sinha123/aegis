/* AEGIS Playground frontend — vanilla ES modules, no build step, no
 frameworks. Served as static files by the FastAPI backend.

 Workflow: Upload -> Inspect -> Map -> Configure -> Execute -> Explore ->
 Export. Every number rendered here comes from the real C++ engines. */

'use strict';

// ------------------------------------------------------------------ state

const S = {
  step: 'upload',
  datasetId: null,
  inspection: null,      // last inspection report (incl. compatibility)
  recommended: null,       // sample-recommended module/mapping/config
  catalog: [],            // module catalog from /api/modules
  module: null,           // selected module id
  mapping: {},
  config: {},
  run: null,             // last run record
};

const STEPS = [
  ['upload', 'Upload'], ['inspect', 'Inspect'], ['map', 'Map'],
  ['run', 'Execute'], ['explore', 'Explore'],
];

const $ = (sel, el = document) => el.querySelector(sel);
const $$ = (sel, el = document) => [...el.querySelectorAll(sel)];
const el = (tag, cls, html) => {
  const n = document.createElement(tag);
  if (cls) n.className = cls;
  if (html !== undefined) n.innerHTML = html;
  return n;
};
const esc = (s) => String(s ?? '').replace(/[&<>"']/g,
  (c) => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const fmt = (n) => (typeof n === 'number' && !Number.isInteger(n))
  ? n.toLocaleString(undefined, {maximumFractionDigits: 4})
  : (n ?? '').toLocaleString?.() ?? String(n);

// -------------------------------------------------------------------- api

async function api(path, opts = {}) {
  const tok = localStorage.getItem('aegis_token');
  if (tok) {
    opts.headers = {...(opts.headers || {}), 'X-Access-Token': tok};
  }
  const res = await fetch(path, opts);
  // Token-gated deployments: prompt once on 401, store, retry once.
  if (res.status === 401 && !opts._retried) {
    const t = prompt('This deployment is access-protected.\nEnter the access token:');
    if (t) localStorage.setItem('aegis_token', t);
    return api(path, {...opts, _retried: true});
  }
  let body = null;
  try { body = await res.json(); } catch { /* non-JSON */ }
  if (!res.ok) {
    const msg = body?.error || body?.detail || `HTTP ${res.status}`;
    const err = new Error(msg);
    err.status = res.status;
    err.body = body;
    throw err;
  }
  return body;
}

function toast(msg, isError = false) {
  const t = $('#toast');
  t.textContent = msg;
  t.className = 'toast' + (isError ? ' error' : '');
  t.hidden = false;
  clearTimeout(t._h);
  t._h = setTimeout(() => { t.hidden = true; }, isError ? 5000 : 2600);
}

// ---------------------------------------------------------------- stepper

function renderStepper() {
  const nav = $('#stepper');
  nav.innerHTML = '';
  const idx = STEPS.findIndex(([id]) => id === S.step);
  STEPS.forEach(([id, label], i) => {
    const b = el('button', null,
      `<span class="n">${i + 1}</span>${label}`);
    if (i === idx) b.classList.add('active');
    else if (i < idx) b.classList.add('done');
    const reachable =
      (id === 'upload') ||
      (id === 'inspect' && S.inspection) ||
      (id === 'map' && S.inspection) ||
      (id === 'explore' && S.run);
    b.disabled = !reachable && i >= idx;
    b.addEventListener('click', () => {
      if (b.disabled) return;
      go(id);
    });
    nav.appendChild(b);
  });
}

function go(step) {
  S.step = step;
  renderStepper();
  const view = $('#view');
  view.innerHTML = '';
  const tpl = $(`#tpl-${step === 'run' ? 'run' : step}`);
  view.appendChild(tpl.content.cloneNode(true));
  const renderers = {
    upload: renderUpload, inspect: renderInspect, map: renderMap,
    run: () => {}, explore: renderExplore,
  };
  renderers[step]?.();
  window.scrollTo({top: 0});
}

// ------------------------------------------------------------------ upload

async function renderUpload() {
  // samples
  const cards = $('#sample-cards');
  try {
    const {samples} = await api('/api/samples');
    for (const s of samples) {
      const c = el('div', 'card clickable', `
        <h4>${esc(s.filename)} <span class="tag synth">SYNTHETIC</span></h4>
        <p>${esc(s.note)}</p>
        <p><span class="tag ok">module: ${esc(s.recommended_module)}</span></p>`);
      c.addEventListener('click', async () => {
        c.style.opacity = .5;
        try {
          const rep = await api(`/api/samples/${s.name}/load`, {method: 'POST'});
          acceptInspection(rep, rep.recommended);
          toast(`Loaded ${s.filename} (${rep.row_count} rows)`);
        } catch (e) { toast(e.message, true); c.style.opacity = 1; }
      });
      cards.appendChild(c);
    }
  } catch (e) { cards.appendChild(el('p', 'error', esc(e.message))); }

  // latency needs no dataset — surface a direct path
  const noData = el('div', 'card clickable', `
    <h4>Latency Model <span class="tag ok">no dataset needed</span></h4>
    <p>Configure discrete latency distributions and sample the frozen T3
    model directly — reproducible draws, percentile stats.</p>`);
  noData.addEventListener('click', () => {
    S.datasetId = null;
    S.inspection = null;
    S.module = 'latency';
    S.mapping = {};
    go('map');
  });
  cards.appendChild(noData);

  // synthetic generator
  $('#syn-btn').addEventListener('click', async () => {
    const kind = $('#syn-kind').value;
    const rows = Math.max(1, Math.min(200000, +$('#syn-rows').value || 1000));
    const seed = +$('#syn-seed').value || 0;
    try {
      const rep = await api('/api/synthetic', {
        method: 'POST', headers: {'Content-Type': 'application/json'},
        body: JSON.stringify({kind, rows, seed}),
      });
      acceptInspection(rep, null);
      toast(`Generated ${rep.row_count} synthetic rows`);
    } catch (e) { toast(e.message, true); }
  });

  // dropzone
  const dz = $('#dropzone');
  const fi = $('#file-input');
  dz.addEventListener('click', () => fi.click());
  dz.addEventListener('keydown', (e) => { if (e.key === 'Enter') fi.click(); });
  ['dragenter', 'dragover'].forEach((ev) =>
    dz.addEventListener(ev, (e) => { e.preventDefault(); dz.classList.add('drag'); }));
  ['dragleave', 'drop'].forEach((ev) =>
    dz.addEventListener(ev, (e) => { e.preventDefault(); dz.classList.remove('drag'); }));
  dz.addEventListener('drop', (e) => {
    const f = e.dataTransfer?.files?.[0];
    if (f) uploadFile(f);
  });
  fi.addEventListener('change', () => {
    if (fi.files[0]) uploadFile(fi.files[0]);
  });
}

async function uploadFile(file) {
  const err = $('#upload-error');
  err.hidden = true;
  const fd = new FormData();
  fd.append('file', file);
  try {
    const rep = await api('/api/upload', {method: 'POST', body: fd});
    acceptInspection(rep, null);
    toast(`Uploaded ${file.name} — ${rep.row_count} rows inspected`);
  } catch (e) {
    err.textContent = e.message;
    err.hidden = false;
  }
}

function acceptInspection(report, recommended) {
  S.datasetId = report.dataset_id;
  S.inspection = report;
  S.recommended = recommended || null;
  S.module = null;
  S.mapping = {};
  S.config = {};
  go('inspect');
}

// ----------------------------------------------------------------- inspect

function renderInspect() {
  const r = S.inspection;
  const sum = $('#inspect-summary');
  const stats = [
    ['file', esc(r.filename)], ['size', esc(r.size_human)],
    ['rows', fmt(r.row_count)], ['columns', fmt(r.column_count)],
    ['duplicate rows', fmt(r.duplicate_rows)], ['parser', esc(r.parser)],
  ];
  sum.innerHTML = stats.map(([k, v]) =>
    `<div class="stat"><div class="k">${k}</div><div class="v">${v}</div></div>`)
    .join('');

  const fnd = $('#inspect-findings');
  (r.findings || []).forEach((f) => {
    const cls = /duplicate|missing|truncat|skip|inconsistent/i.test(f) ? 'warn' : '';
    fnd.appendChild(el('div', `f ${cls}`, esc(f)));
  });
  if (!(r.findings || []).length)
    fnd.appendChild(el('div', 'f good', 'no findings — clean parse'));

  $('#col-count').textContent = r.columns.length;
  const t = $('#inspect-columns');
  t.innerHTML = `<thead><tr><th>column</th><th>type</th><th class="num">missing</th>
    <th class="num">distinct</th><th class="num">min</th><th class="num">max</th>
    <th>format</th><th>samples</th></tr></thead><tbody>` +
    r.columns.map((c) => `<tr>
      <td><code>${esc(c.name)}</code></td>
      <td><span class="type">${esc(c.type)}</span></td>
      <td class="num${c.missing ? ' missing' : ''}">${fmt(c.missing)}</td>
      <td class="num">${fmt(c.distinct)}</td>
      <td class="num">${c.min !== undefined ? fmt(c.min) : '—'}</td>
      <td class="num">${c.max !== undefined ? fmt(c.max) : '—'}</td>
      <td>${c.format ? esc(c.format) + (c.min_iso ? `<br><span class="muted">${esc(c.min_iso)} → ${esc(c.max_iso)}</span>` : '') : '—'}</td>
      <td class="muted">${esc((c.sample_values || []).slice(0, 3).join(', '))}</td>
    </tr>`).join('') + '</tbody>';

  const pv = $('#inspect-preview');
  const cols = r.columns.map((c) => c.name);
  pv.innerHTML = `<thead><tr>${cols.map((c) => `<th>${esc(c)}</th>`).join('')}</tr></thead>
    <tbody>${r.preview_rows.map((row) =>
      `<tr>${cols.map((c) => `<td>${esc(row[c])}</td>`).join('')}</tr>`).join('')}</tbody>`;

  const comp = $('#compat-cards');
  comp.innerHTML = '';
  for (const c of r.compatibility) {
    const card = el('div', `card ${c.applicable ? 'clickable' : 'unavailable'}`, `
      <h4>${esc(c.name)}
        <span class="tag ${c.applicable ? 'ok' : 'no'}">${c.applicable ? 'applicable' : 'not applicable'}</span></h4>
      <p>${c.reasons.map(esc).join('<br>')}</p>`);
    if (c.applicable) {
      card.addEventListener('click', () => {
        S.module = c.module;
        go('map');
      });
    }
    comp.appendChild(card);
  }
  $$('#tpl-inspect [data-nav="map"]').forEach((b) =>
    b.addEventListener('click', () => go('map')));
  $$('#tpl-inspect [data-nav="upload"]').forEach((b) =>
    b.addEventListener('click', () => go('upload')));
}

// --------------------------------------------------------------------- map

async function renderMap() {
  if (!S.catalog.length) {
    try { S.catalog = (await api('/api/modules')).modules; }
    catch (e) { toast(e.message, true); }
  }
  renderModulePicker();
  renderMappingForm();
  renderConfigForm();
  wireRunButtons();
}

function renderModulePicker() {
  const picker = $('#module-picker');
  picker.innerHTML = '';
  const compat = new Map((S.inspection?.compatibility || [])
    .map((c) => [c.module, c]));
  for (const m of S.catalog) {
    const c = compat.get(m.id);
    const applicable = m.id === 'latency' ? true : (c?.applicable ?? false);
    const card = el('div', `card clickable ${S.module === m.id ? 'selected' : ''} ${applicable ? '' : 'unavailable'}`, `
      <h4>${esc(m.name)}
        <span class="tag ${applicable ? 'ok' : 'no'}">${applicable ? 'applicable' : 'missing: ' + esc((c?.missing || []).join(', ') || 'fields')}</span></h4>
      <p><strong>${esc(m.engine)}</strong> — ${esc(m.what_it_does)}</p>
      <p class="muted">⚠ ${esc(m.what_it_is_not)}</p>`);
    card.addEventListener('click', () => {
      if (!applicable) { toast('This dataset lacks required fields for that module', true); return; }
      S.module = m.id;
      S.mapping = {};
      S.config = {};
      if (S.recommended?.module === m.id) {
        S.mapping = S.recommended.mapping;
        S.config = S.recommended.config || {};
      }
      renderModulePicker(); renderMappingForm(); renderConfigForm();
    });
    picker.appendChild(card);
  }
}

function catalogModule() {
  return S.catalog.find((m) => m.id === S.module) || null;
}

function renderMappingForm() {
  const host = $('#mapping-form');
  host.innerHTML = '';
  const m = catalogModule();
  if (!m) { host.appendChild(el('p', 'muted', 'select a module above')); return; }
  if (!m.required_fields.length && !m.optional_fields.length) {
    host.appendChild(el('p', 'muted',
      'This module is configuration-only: no schema mapping required.'));
    return;
  }
  const cols = (S.inspection?.columns || []).map((c) => c.name);
  const grid = el('div', 'map-grid');
  for (const f of [...m.required_fields, ...m.optional_fields]) {
    const req = m.required_fields.includes(f);
    const field = el('div', `map-field ${req ? 'req' : 'opt'}`);
    field.appendChild(el('div', 'fname', `${esc(f.field)} ${req ? '' : '<span class="muted">(optional)</span>'}`));
    field.appendChild(el('div', 'fdesc', esc(f.desc)));
    const sel = el('select');
    sel.innerHTML = `<option value="">— unmapped —</option>` +
      cols.map((c) => `<option value="${esc(c)}">${esc(c)}</option>`).join('');
    const cur = S.mapping[f.field];
    if (cur) {
      const col = cur.column || cur;
      if (cols.includes(col)) sel.value = col;
    }
    sel.addEventListener('change', () => {
      if (sel.value) S.mapping[f.field] = {column: sel.value};
      else delete S.mapping[f.field];
    });
    field.appendChild(sel);
    grid.appendChild(field);
  }
  host.appendChild(grid);
}

function renderConfigForm() {
  const host = $('#config-form');
  host.innerHTML = '';
  const m = catalogModule();
  if (!m) return;
  const grid = el('div', 'config-grid');
  for (const [key, spec] of Object.entries(m.config)) {
    if (typeof spec.default === 'object' && spec.default !== null) {
      // complex config (legs / child / backfill_split): JSON editor
      const field = el('div', 'map-field opt');
      field.appendChild(el('div', 'fname', `${esc(key)} <span class="muted">(JSON)</span>`));
      field.appendChild(el('div', 'fdesc', esc(spec.desc || '')));
      const ta = el('textarea');
      ta.style.cssText = 'min-height:110px;font-family:var(--mono);font-size:11.5px;background:var(--bg2);color:var(--text);border:1px solid var(--line2);border-radius:7px;padding:8px;';
      const cur = S.config[key] ?? spec.default;
      ta.value = JSON.stringify(cur, null, 1);
      ta.addEventListener('change', () => {
        try {
          S.config[key] = JSON.parse(ta.value);
          ta.style.borderColor = '';
        } catch { ta.style.borderColor = 'var(--bad)'; }
      });
      field.appendChild(ta);
      grid.appendChild(field);
      continue;
    }
    const field = el('div', 'map-field opt');
    field.appendChild(el('div', 'fname', esc(key)));
    if (spec.desc) field.appendChild(el('div', 'fdesc', esc(spec.desc)));
    let input;
    if (spec.options) {
      input = el('select');
      input.innerHTML = spec.options.map((o) =>
        `<option value="${esc(o)}">${esc(o)}</option>`).join('');
      input.value = S.config[key] ?? spec.default;
      input.addEventListener('change', () => { S.config[key] = input.value; });
    } else {
      input = el('input');
      input.type = 'number';
      input.value = S.config[key] ?? spec.default;
      if (spec.min !== undefined) input.min = spec.min;
      if (spec.max !== undefined) input.max = spec.max;
      input.addEventListener('change', () => {
        const v = +input.value;
        S.config[key] = Number.isFinite(v) ? v : spec.default;
      });
    }
    field.appendChild(input);
    grid.appendChild(field);
  }
  host.appendChild(grid);
}

function wireRunButtons() {
  $('#validate-btn').addEventListener('click', validateDryRun);
  $('#run-btn').addEventListener('click', executeRun);
}

async function validateDryRun() {
  const out = $('#validate-out');
  out.hidden = false;
  out.innerHTML = 'validating…';
  if (!S.datasetId) {
    out.innerHTML = '<p class="muted">This module is configuration-only: ' +
      'it has no dataset to dry-run against — press Execute to validate ' +
      'and run it on the real engine.</p>';
    return;
  }
  try {
    const rep = await api(`/api/datasets/${S.datasetId}/validate`, {
      method: 'POST', headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({module: S.module, mapping: S.mapping, config: S.config}),
    });
    const errors = rep.conversion_errors || [];
    out.innerHTML = `
      <p><span class="tag ok">VALID</span> command <code>${esc(rep.command)}</code> ·
      ${fmt(rep.rows_used)} rows will be sent · binary: ${esc(rep.binary)}</p>
      ${errors.length ? `<div class="findings">${errors.map((e) => `<div class="f warn">${esc(e)}</div>`).join('')}</div>` : ''}
      <details><summary>exact engine request (JSON)</summary><pre>${esc(JSON.stringify(rep.engine_request, null, 2))}</pre></details>`;
  } catch (e) {
    out.innerHTML = `<p class="error">${esc(e.message)}</p>` +
      (e.body?.errors ? `<div class="findings">${e.body.errors.map((x) => `<div class="f warn">${esc(x)}</div>`).join('')}</div>` : '');
  }
}

async function executeRun() {
  go('run');
  try {
    const body = {module: S.module, mapping: S.mapping, config: S.config};
    if (S.datasetId) body.dataset_id = S.datasetId;
    const run = await api('/api/runs', {
      method: 'POST', headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(body),
    });
    S.run = run;
    toast(`Engine finished in ${run.duration_ms} ms`);
    go('explore');
  } catch (e) {
    toast(e.message, true);
    go('map');
    const out = $('#validate-out');
    if (out) {
      out.hidden = false;
      out.innerHTML = `<p class="error">${esc(e.message)}</p>` +
        (e.body?.errors ? `<div class="findings">${e.body.errors.map((x) => `<div class="f warn">${esc(x)}</div>`).join('')}</div>` : '');
    }
  }
}

// ----------------------------------------------------------------- explore

const CSV_TABLES = {
  match: ['orders', 'fills', 'final_levels', 'order_history'],
  trades: ['event_outcomes', 'ledger'],
  l2: ['event_outcomes', 'final_bids', 'final_asks'],
  sched: ['trace'],
  latency: ['stats', 'histograms'],
};

function renderExplore() {
  const run = S.run;
  const r = run.result;
  $('#explore-title').innerHTML =
    `${esc(run.module)} · <span class="muted">${fmt(run.rows_used)} rows · ${run.duration_ms} ms · run ${esc(run.run_id)}</span>`;
  const body = $('#explore-body');
  body.innerHTML = '';

  const {mkStats, mkTable, mkStateChip, mkLadder, mkHistogram, mkTrace} = X;

  if (run.module === 'match') {
    body.appendChild(mkStats([
      ['orders placed', fmt(run.result.order_results.length)],
      ['accepted', fmt(run.result.order_results.filter((o) => o.accepted).length)],
      ['fills', fmt(run.result.order_results.reduce((a, o) => a + (o.fills?.length || 0), 0))],
      ['book invariants', run.result.book_invariants_ok ? 'PASS' : 'FAIL'],
      ['maker fees', fmt(run.result.maker_fee_total)],
      ['taker fees', fmt(run.result.taker_fee_total)],
    ]));
    body.appendChild(mkLadder(run.result.final_levels, 'final resting book'));
    const fills = run.result.order_results.flatMap((o) => o.fills || []);
    body.appendChild(mkTable(fills.slice(0, 300), 'fills',
      ['aggressor_id', 'resting_id', 'aggressor_side', 'price', 'lots', 'maker_fee', 'taker_fee']));
    body.appendChild(mkTable(run.result.order_history.slice(0, 300), 'order lifecycle (four-term accounting)',
      ['order_id', 'submitted_lots', 'filled_lots', 'cancelled_lots', 'stp_cancelled_lots', 'remaining_lots', 'invariant_ok']));
  } else if (run.module === 'trades') {
    const c = r.counters;
    body.appendChild(mkStats([
      ['state', mkStateChip(r.final_state)],
      ['ledger', fmt(r.ledger.length)],
      ['ws accepted', fmt(c.ws_accepted)],
      ['rest accepted', fmt(c.rest_accepted)],
      ['duplicates', fmt(c.duplicates)],
      ['gaps / pages', `${fmt(c.gaps_opened)} / ${fmt(c.gap_pages)}`],
    ]));
    body.appendChild(mkTable(r.event_outcomes.slice(0, 400), 'event outcomes',
      ['index', 'a', 'outcome']));
    body.appendChild(mkTable(r.ledger.slice(0, 400), 'accepted ledger',
      ['a', 'p', 'q', 'f', 'l', 'T', 'm', 'source']));
  } else if (run.module === 'l2') {
    const c = r.counters;
    body.appendChild(mkStats([
      ['state', mkStateChip(r.final_state)],
      ['last update id', fmt(r.last_update_id)],
      ['snapshots', fmt(c.snapshots_applied)],
      ['diffs applied', fmt(c.diffs_applied)],
      ['stale dropped', fmt(c.stale_dropped)],
      ['resyncs', fmt(c.resyncs)],
      ['invariant', r.invariant_ok ? 'PASS' : 'FAIL'],
    ]));
    const ladder = [];
    for (const b of r.final_bids) ladder.push({side: 'bid', price: b.price, aggregate_lots: b.qty, order_count: ''});
    for (const a of r.final_asks) ladder.push({side: 'ask', price: a.price, aggregate_lots: a.qty, order_count: ''});
    body.appendChild(mkLadder(ladder, 'final book'));
    body.appendChild(mkTable(r.event_outcomes.slice(0, 400), 'sync outcomes (frozen M3 rules)',
      ['index', 'kind', 'U', 'u', 'outcome']));
  } else if (run.module === 'sched') {
    body.appendChild(mkStats([
      ['executed', fmt(r.counters.executed)],
      ['digest', `<span class="digest">${esc(r.digest_hex)}</span>`],
      ['replay identical', r.replay_check.identical ? 'YES' : 'NO'],
      ['final vtime', fmt(r.now_ns) + ' ns'],
      ['pending', fmt(r.pending_live)],
    ]));
    body.appendChild(mkTrace(r.trace_lines, `deterministic trace (first ${Math.min(200, r.trace_lines.length)} of ${fmt(r.trace_lines.length)})`));
  } else if (run.module === 'latency') {
    body.appendChild(mkStats([
      ['samples', fmt(r.samples)], ['seed', fmt(r.seed)],
      ['coupling', esc(r.coupling)], ['draws', fmt(r.draws_consumed)],
      ['simulated', r.simulated ? 'YES (not measured)' : '?'],
    ]));
    for (const [leg, st] of Object.entries(r.stats)) {
      body.appendChild(X.mkPanel2(`<b>${esc(leg)}</b> leg — p50 ${fmt(st.p50_ns)} ns · p99 ${fmt(st.p99_ns)} ns · max ${fmt(st.max_ns)} ns`));
      body.appendChild(mkHistogram(r.histograms[leg], leg));
    }
    body.appendChild(mkTable(r.first_draws, 'first draws (reproducible for seed)',
      ['i', 'feed_ns', 'outbound_ns', 'exchange_ns', 'decision_ns']));
    body.appendChild(el('p', 'f warn',
      'SIMULATED, NOT MEASURED: synthetic discrete distributions; identical (config, seed) reproduces this exact sequence.'));
  }

  if (run.conversion_errors?.length) {
    const d = el('details');
    d.appendChild(el('summary', null, `conversion notes (${run.conversion_errors.length})`));
    run.conversion_errors.slice(0, 50).forEach((e) =>
      d.appendChild(el('div', 'f warn', esc(e))));
    body.appendChild(d);
  }

  // exports
  // downloads opened in a new tab cannot send headers -> ?token=
  const tokQ = () => {
    const t = localStorage.getItem('aegis_token');
    return t ? `&token=${encodeURIComponent(t)}` : '';
  };
  $$('[data-action="export-json"]').forEach((b) =>
    b.addEventListener('click', () =>
      window.open(`/api/runs/${run.run_id}/export?format=json${tokQ()}`, '_blank')));
  $$('[data-action="export-report"]').forEach((b) =>
    b.addEventListener('click', () =>
      window.open(`/api/runs/${run.run_id}/export?format=report${tokQ()}`, '_blank')));
  const csvBtn = $('#export-csv-btn');
  const tables = CSV_TABLES[run.module] || [];
  csvBtn.addEventListener('click', (ev) => {
    if (tables.length <= 1) {
      window.open(`/api/runs/${run.run_id}/export?format=csv${tokQ()}`, '_blank');
      return;
    }
    // small inline menu
    ev.stopPropagation();
    const menu = el('div', null);
    menu.style.cssText = 'position:absolute;display:flex;flex-direction:column;gap:4px;background:var(--panel2);border:1px solid var(--line2);border-radius:8px;padding:8px;z-index:60;';
    csvBtn.parentNode.style.position = 'relative';
    tables.forEach((t) => {
      const a = el('button', 'btn ghost', `⤓ ${t}.csv`);
      a.style.fontSize = '12px';
      a.addEventListener('click', () => {
        window.open(`/api/runs/${run.run_id}/export/csv?table=${t}${tokQ().replace('&', '?')}`, '_blank');
        menu.remove();
      });
      menu.appendChild(a);
    });
    csvBtn.parentNode.appendChild(menu);
    setTimeout(() => document.addEventListener('click', () => menu.remove(), {once: true}), 0);
  });
  $$('[data-nav="map"]').forEach((b) =>
    b.addEventListener('click', () => go('map')));
}

// ------------------------------------------------------------- render kit

const X = {
  mkStats(pairs) {
    const g = el('div', 'statgrid');
    for (const [k, v] of pairs)
      g.appendChild(el('div', 'stat', `<div class="k">${k}</div><div class="v">${v}</div>`));
    return g;
  },
  mkTable(rows, title, cols) {
    if (!rows?.length) return el('p', 'muted', `${esc(title)}: no rows`);
    const wrap = el('div', 'table-wrap');
    wrap.innerHTML = `<p class="muted" style="margin:2px 0 8px">${esc(title)} (${fmt(rows.length)} rows shown)</p>
      <table><thead><tr>${cols.map((c) => `<th>${esc(c)}</th>`).join('')}</tr></thead>
      <tbody>${rows.map((r) => `<tr>${cols.map((c) =>
        `<td>${typeof r[c] === 'boolean' ? (r[c] ? 'true' : 'false') : fmt(r[c])}</td>`).join('')}</tr>`).join('')}</tbody></table>`;
    return wrap;
  },
  mkStateChip(state) {
    return `<span class="state-chip ${esc(state)}">${esc(state)}</span>`;
  },
  mkLadder(levels, title) {
    const p = el('div');
    p.appendChild(el('p', 'muted', `${esc(title)} — bids (green) vs asks (red), integer ticks`));
    const ladder = el('div', 'ladder');
    const bidSide = el('div', 'side');
    const askSide = el('div', 'side');
    levels.filter((l) => (l.side === 'bid' || l.side === 'ask')).forEach((l) => {
      const row = el('div', `lvl ${l.side}`,
        `<span class="px">${fmt(l.price)}</span><span>${fmt(l.aggregate_lots)}${l.order_count ? ` <span class="muted">(${fmt(l.order_count)}o)</span>` : ''}</span>`);
      (l.side === 'bid' ? bidSide : askSide).appendChild(row);
    });
    ladder.append(bidSide, askSide);
    p.appendChild(ladder);
    return p;
  },
  mkHistogram(buckets, leg) {
    const p = el('div');
    const max = Math.max(...buckets.map((b) => b.count), 1);
    const h = el('div', 'histogram');
    buckets.forEach((b) => {
      const bar = el('div', 'bar');
      bar.style.height = `${Math.max(1, (b.count / max) * 100)}%`;
      bar.title = `${b.lo_ns}–${b.hi_ns} ns: ${b.count}`;
      h.appendChild(bar);
    });
    p.appendChild(el('p', 'muted', `${esc(leg)} latency histogram (ns)`));
    p.appendChild(h);
    p.appendChild(el('div', 'histogram-labels',
      `<span>${fmt(buckets[0].lo_ns)}</span><span>${fmt(buckets[buckets.length - 1].hi_ns)}</span>`));
    return p;
  },
  mkTrace(lines, title) {
    const p = el('div');
    p.appendChild(el('p', 'muted', esc(title)));
    const box = el('div', 'trace-box');
    box.textContent = lines.slice(0, 200).join('\n');
    p.appendChild(box);
    return p;
  },
  mkPanel2(text) {
    return el('p', 'muted', text);
  },
};

// ------------------------------------------------------------------- boot

async function boot() {
  renderStepper();
  try {
    const h = await api('/api/health');
    const badge = $('#engine-badge');
    badge.textContent = h.engine_ready ? 'engine: ready' : 'engine: OFFLINE';
    if (!h.engine_ready) badge.classList.add('off');
  } catch {
    const badge = $('#engine-badge');
    badge.textContent = 'backend: offline';
    badge.classList.add('off');
  }
  go('upload');
}

boot();
