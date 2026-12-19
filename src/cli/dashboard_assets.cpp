// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Miner contributors
#include "dashboard_assets.hpp"

namespace tst::dashboard {
std::string_view html() {
    return R"TST_ASSET(<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <meta name="color-scheme" content="dark">
  <meta name="referrer" content="no-referrer">
  <title>TST Observatory 2.0 — Mining Intelligence</title>
  <link rel="icon" href="/favicon.svg" type="image/svg+xml">
  <link rel="stylesheet" href="/app.css">
  <script src="/app.js" defer></script>
</head>
<body>
  <a class="skip-link" href="#main">Skip to dashboard</a>
  <header class="topbar">
    <div class="brand">
      <span class="brand-mark" aria-hidden="true">◈</span>
      <div>
        <h1>TST Observatory <span class="version">2.0</span></h1>
        <p class="subtitle">Local mining intelligence · read-only</p>
      </div>
    </div>
    <div class="status-row" aria-label="Connection status">
      <span id="conn-badge" class="badge neutral">connecting</span>
      <span id="fresh-badge" class="badge neutral">waiting</span>
      <span id="node-badge" class="badge neutral">node —</span>
      <span id="clock-badge" class="badge neutral">—</span>
    </div>
  </header>

  <main id="main" class="layout">
    <section id="offline-banner" class="banner hidden" role="status"></section>

    <section class="panel hero" aria-labelledby="overview-title">
      <div class="panel-head">
        <h2 id="overview-title">Session overview</h2>
        <div class="meta-line">
          <span>Profile <strong id="meta-profile">—</strong></span>
          <span>Engine <strong id="meta-engine">—</strong></span>
          <span>Layout <strong id="meta-layout">—</strong></span>
          <span>Mode <strong id="meta-mode">—</strong></span>
          <span>Session <strong id="meta-session">—</strong></span>
          <span>Uptime <strong id="meta-uptime">—</strong></span>
        </div>
      </div>
      <div class="kpi-grid">
        <article class="kpi"><span class="kpi-label">Useful graph rate</span><strong id="kpi-useful">—</strong><span id="kpi-useful-sub" class="kpi-sub">rolling</span></article>
        <article class="kpi"><span class="kpi-label">Solver rate</span><strong id="kpi-solver">—</strong><span id="kpi-solver-sub" class="kpi-sub">rolling</span></article>
        <article class="kpi"><span class="kpi-label">Power</span><strong id="kpi-power">—</strong><span id="kpi-power-sub" class="kpi-sub">measured boards</span></article>
        <article class="kpi"><span class="kpi-label">Efficiency</span><strong id="kpi-eff">—</strong><span id="kpi-eff-sub" class="kpi-sub">rolling</span></article>
        <article class="kpi"><span class="kpi-label">Board energy</span><strong id="kpi-energy">—</strong><span id="kpi-energy-sub" class="kpi-sub">session coverage</span></article>
        <article class="kpi"><span class="kpi-label">Board energy cost</span><strong id="kpi-cost">—</strong><span id="kpi-cost-sub" class="kpi-sub">GPU board estimate</span></article>
        <article class="kpi"><span class="kpi-label">Accepted / submitted</span><strong id="kpi-accepted">—</strong><span id="kpi-accepted-sub" class="kpi-sub">pool acknowledged</span></article>
        <article class="kpi"><span class="kpi-label">Rejected / stale / lost</span><strong id="kpi-rejects">—</strong><span id="kpi-rejects-sub" class="kpi-sub">share outcomes</span></article>
      </div>
    </section>

    <section class="panel" aria-labelledby="protection-title">
      <div class="panel-head"><h2 id="protection-title">Protection, pool and network</h2></div>
      <div class="status-grid">
        <article class="status-card">
          <h3>Guardian</h3>
          <p><span id="guardian-state" class="badge neutral">—</span></p>
          <p id="guardian-detail" class="muted">—</p>
        </article>
        <article class="status-card">
          <h3>Watchdog</h3>
          <p><span id="watchdog-state" class="badge neutral">—</span></p>
          <p id="watchdog-detail" class="muted">—</p>
        </article>
        <article class="status-card">
          <h3>Pool connectivity</h3>
          <p><span id="pool-state" class="badge neutral">—</span></p>
          <p id="pool-detail" class="muted">—</p>
        </article>
        <article class="status-card">
          <h3>Swap node</h3>
          <p><span id="node-state" class="badge neutral">—</span></p>
          <p id="node-detail" class="muted">—</p>
        </article>
      </div>
    </section>

    <section class="panel" aria-labelledby="devices-title">
      <div class="panel-head">
        <h2 id="devices-title">Devices</h2>
        <span id="devices-count" class="muted">0 devices</span>
      </div>
      <div id="devices" class="device-grid"></div>
    </section>

    <section class="panel" aria-labelledby="charts-title">
      <div class="panel-head">
        <h2 id="charts-title">Historical telemetry</h2>
        <span id="history-meta" class="muted">history unavailable</span>
      </div>
      <div class="chart-grid">
        <article class="chart-card">
          <div class="chart-head"><h3>Graph rate</h3><div class="legend"><span class="dot lavender"></span>useful <span class="dot sky"></span>solver</div></div>
          <canvas id="chart-rate" height="200" aria-label="Graph rate chart"></canvas>
          <p id="chart-rate-empty" class="chart-empty">No history samples yet</p>
        </article>
        <article class="chart-card">
          <div class="chart-head"><h3>Power</h3><div class="legend"><span class="dot peach"></span>watts</div></div>
          <canvas id="chart-power" height="200" aria-label="Power chart"></canvas>
          <p id="chart-power-empty" class="chart-empty">No history samples yet</p>
        </article>
        <article class="chart-card">
          <div class="chart-head"><h3>Temperature</h3><div class="legend"><span class="dot red"></span>core <span class="dot peach"></span>hotspot <span class="dot yellow"></span>memory</div></div>
          <canvas id="chart-temp" height="200" aria-label="Temperature chart"></canvas>
          <p id="chart-temp-empty" class="chart-empty">No history samples yet</p>
        </article>
        <article class="chart-card">
          <div class="chart-head"><h3>Efficiency</h3><div class="legend"><span class="dot green"></span>g/J</div></div>
          <canvas id="chart-eff" height="200" aria-label="Efficiency chart"></canvas>
          <p id="chart-eff-empty" class="chart-empty">No history samples yet</p>
        </article>
      </div>
      <p id="coverage-detail" class="muted small"></p>
    </section>

    <section class="panel" aria-labelledby="node-blocks-title">
      <div class="panel-head">
        <h2 id="node-blocks-title">Block semantics &amp; node observations</h2>
        <span class="muted small">Read-only node RPC; no block submission</span>
      </div>
      <div class="split-grid">
        <div>
          <h3>Distinct proof and block states</h3>
          <ul id="semantics-list" class="semantics-list">
            <li>Locally discovered proofs: <strong id="sem-proofs">—</strong></li>
            <li>Pool-accepted shares: <strong id="sem-accepted">—</strong></li>
            <li>Block candidates: <strong>unavailable</strong></li>
            <li>Node-observed chain blocks: <strong id="sem-node-blocks">—</strong></li>
            <li>Confirmations threshold: <strong id="sem-threshold">—</strong></li>
          </ul>
          <p id="semantics-note" class="muted small">An accepted share is never promoted to a block candidate or confirmed block.</p>
        </div>
        <div>
          <h3>Observed chain blocks</h3>
          <div class="table-wrap">
            <table>
              <thead><tr><th>Height</th><th>Hash</th><th>Confirmations</th><th>Confirmed</th><th>Difficulty</th></tr></thead>
              <tbody id="blocks-body"><tr><td colspan="5" class="muted">Node integration disabled or unavailable</td></tr></tbody>
            </table>
          </div>
        </div>
      </div>
    </section>

    <section class="panel" aria-labelledby="sessions-title">
      <div class="panel-head">
        <h2 id="sessions-title">Mining uptime &amp; session history</h2>
        <span id="lifetime-summary" class="muted">—</span>
      </div>
      <div class="table-wrap">
        <table>
          <thead><tr><th>Session</th><th>Started</th><th>Ended</th><th>Reason</th><th>Attempts</th><th>Graphs</th><th>A / R / S / L</th><th>Uptime</th><th>Energy</th></tr></thead>
          <tbody id="sessions-body"><tr><td colspan="9" class="muted">Persistent statistics disabled or unavailable</td></tr></tbody>
        </table>
      </div>
    </section>

    <section class="panel" aria-labelledby="export-title">
      <div class="panel-head">
        <h2 id="export-title">Export</h2>
        <span class="muted small">Read-only GET endpoints; no configuration or credentials are included</span>
      </div>
      <div class="export-row">
        <a class="button" href="/v1/export.csv" download="tst-observatory-history.csv">Download history CSV</a>
        <a class="button" href="/v1/export.json" download="tst-observatory-export.json">Download full JSON</a>
        <a class="button secondary" href="/v1/telemetry">View telemetry JSON</a>
        <a class="button secondary" href="/v1/coordinator">Coordinator contract</a>
      </div>
    </section>

    <section class="panel" aria-labelledby="unavailable-title">
      <div class="panel-head"><h2 id="unavailable-title">Capabilities &amp; boundaries</h2></div>
      <p class="muted small">This dashboard is read-only. It cannot pause/resume mining, run commands, mutate configuration, or control hardware. Optional features remain explicitly unavailable when not configured or not supported by the underlying interface.</p>
      <ul id="unavailable-list" class="semantics-list"></ul>
    </section>
  </main>

  <footer class="footer">
    <span>TST Swap Miner · Observatory 2.0 · loopback only</span>
    <span id="footer-updated">—</span>
  </footer>
  <noscript><div class="banner">JavaScript is required to display live telemetry. The read-only API remains available at <code>/v1/telemetry</code>.</div></noscript>
</body>
</html>
)TST_ASSET";
}
std::string_view css() {
    return R"TST_ASSET(:root {
  --base: #1e1e2e;
  --mantle: #181825;
  --crust: #11111b;
  --surface0: #313244;
  --surface1: #45475a;
  --surface2: #585b70;
  --overlay0: #6c7086;
  --subtext0: #a6adc8;
  --subtext1: #bac2de;
  --text: #cdd6f4;
  --lavender: #b4befe;
  --blue: #89b4fa;
  --sapphire: #74c7ec;
  --sky: #89dceb;
  --teal: #94e2d5;
  --green: #a6e3a1;
  --yellow: #f9e2af;
  --peach: #fab387;
  --maroon: #eba0ac;
  --red: #f38ba8;
  --mauve: #cba6f7;
  --pink: #f5c2e7;
  --radius: 14px;
  --shadow: 0 10px 30px rgba(0, 0, 0, 0.28);
  font-family: ui-sans-serif, system-ui, -apple-system, "Segoe UI", Roboto, "Noto Sans", sans-serif;
  color: var(--text);
  background: var(--base);
  color-scheme: dark;
}
* { box-sizing: border-box; }
html, body { margin: 0; min-height: 100%; }
body {
  background:
    radial-gradient(1100px 600px at 85% -10%, rgba(203, 166, 247, 0.14), transparent 60%),
    radial-gradient(900px 500px at -10% 20%, rgba(137, 220, 235, 0.08), transparent 55%),
    var(--base);
  line-height: 1.45;
}
.skip-link { position: absolute; left: -9999px; top: 0; background: var(--lavender); color: var(--crust); padding: 8px 12px; z-index: 20; }
.skip-link:focus { left: 12px; top: 12px; }
.topbar {
  display: flex; flex-wrap: wrap; gap: 14px; align-items: center; justify-content: space-between;
  padding: 18px clamp(14px, 3vw, 36px);
  border-bottom: 1px solid rgba(88, 91, 112, 0.35);
  background: rgba(24, 24, 37, 0.86);
  backdrop-filter: blur(10px);
  position: sticky; top: 0; z-index: 10;
}
.brand { display: flex; gap: 12px; align-items: center; }
.brand-mark {
  width: 42px; height: 42px; border-radius: 12px; display: grid; place-items: center;
  background: linear-gradient(145deg, var(--surface0), var(--mantle));
  color: var(--mauve); font-size: 24px; border: 1px solid var(--surface1);
}
h1 { font-size: clamp(1.05rem, 2.2vw, 1.35rem); margin: 0; letter-spacing: 0.01em; }
.version { color: var(--mauve); font-weight: 700; }
.subtitle { margin: 2px 0 0; color: var(--subtext0); font-size: 0.78rem; }
.status-row { display: flex; flex-wrap: wrap; gap: 8px; }
.badge {
  display: inline-flex; align-items: center; gap: 5px; padding: 4px 10px; border-radius: 999px;
  font-size: 0.75rem; font-weight: 650; border: 1px solid transparent; white-space: nowrap;
  background: var(--surface0); color: var(--subtext1);
}
.badge.good { background: rgba(166, 227, 161, 0.14); color: var(--green); border-color: rgba(166, 227, 161, 0.3); }
.badge.warn { background: rgba(249, 226, 175, 0.14); color: var(--yellow); border-color: rgba(249, 226, 175, 0.3); }
.badge.bad { background: rgba(243, 139, 168, 0.14); color: var(--red); border-color: rgba(243, 139, 168, 0.3); }
.badge.info { background: rgba(137, 180, 250, 0.14); color: var(--blue); border-color: rgba(137, 180, 250, 0.3); }
.badge.mauve { background: rgba(203, 166, 247, 0.14); color: var(--mauve); border-color: rgba(203, 166, 247, 0.3); }
.badge.neutral { background: var(--surface0); color: var(--subtext0); border-color: var(--surface1); }
.layout { width: min(1500px, 100%); margin: 0 auto; padding: clamp(14px, 2.5vw, 30px); display: grid; gap: 18px; min-width: 0; }
.layout > * { min-width: 0; }
.panel {
  background: linear-gradient(180deg, rgba(49, 50, 68, 0.72), rgba(30, 30, 46, 0.86));
  border: 1px solid rgba(88, 91, 112, 0.42);
  border-radius: var(--radius); padding: clamp(14px, 2vw, 22px); box-shadow: var(--shadow);
  min-width: 0; max-width: 100%;
}
.panel-head { display: flex; flex-wrap: wrap; align-items: baseline; justify-content: space-between; gap: 8px 16px; margin-bottom: 14px; }
h2 { margin: 0; font-size: 1.05rem; letter-spacing: 0.01em; }
h3 { margin: 0 0 8px; font-size: 0.9rem; color: var(--subtext1); font-weight: 650; }
.muted { color: var(--subtext0); }
.small { font-size: 0.78rem; }
.meta-line { display: flex; flex-wrap: wrap; gap: 8px 18px; color: var(--subtext0); font-size: 0.78rem; }
.meta-line strong { color: var(--text); font-weight: 650; }
.kpi-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(170px, 1fr)); gap: 12px; }
.kpi {
  background: rgba(24, 24, 37, 0.72); border: 1px solid rgba(88, 91, 112, 0.34);
  border-radius: 12px; padding: 12px 14px; display: grid; gap: 4px; min-width: 0;
}
.kpi-label { color: var(--subtext0); font-size: 0.74rem; text-transform: uppercase; letter-spacing: 0.05em; }
.kpi strong { font-size: clamp(1.05rem, 2vw, 1.35rem); font-variant-numeric: tabular-nums; color: var(--text); overflow-wrap: anywhere; }
.kpi-sub { color: var(--overlay0); font-size: 0.72rem; }
.status-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(220px, 100%), 1fr)); gap: 12px; min-width: 0; }
.status-card {
  background: rgba(24, 24, 37, 0.62); border: 1px solid rgba(88, 91, 112, 0.3);
  border-radius: 12px; padding: 12px 14px; min-width: 0;
}
.status-card p { margin: 6px 0 0; overflow-wrap: anywhere; }
.device-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(310px, 1fr)); gap: 14px; }
.device-card {
  background: rgba(24, 24, 37, 0.7); border: 1px solid rgba(88, 91, 112, 0.35);
  border-radius: 12px; padding: 14px; display: grid; gap: 10px; min-width: 0;
}
.device-card.stale { border-color: rgba(249, 226, 175, 0.4); }
.device-card.unavailable { border-color: rgba(243, 139, 168, 0.35); opacity: 0.9; }
.device-head { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; justify-content: space-between; }
.device-id { font-weight: 700; font-size: 0.95rem; overflow-wrap: anywhere; }
.device-name { color: var(--subtext1); font-size: 0.82rem; }
.device-tags { display: flex; flex-wrap: wrap; gap: 6px; }
.metric-grid { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 8px 12px; }
.metric { display: flex; flex-direction: column; gap: 1px; min-width: 0; }
.metric span { color: var(--subtext0); font-size: 0.72rem; }
.metric strong { font-size: 0.88rem; font-variant-numeric: tabular-nums; overflow-wrap: anywhere; }
.device-footer { color: var(--overlay0); font-size: 0.72rem; overflow-wrap: anywhere; }
.chart-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(320px, 1fr)); gap: 14px; }
.chart-card {
  background: rgba(24, 24, 37, 0.66); border: 1px solid rgba(88, 91, 112, 0.32);
  border-radius: 12px; padding: 12px; min-width: 0; position: relative;
}
.chart-head { display: flex; flex-wrap: wrap; gap: 8px; justify-content: space-between; align-items: center; margin-bottom: 8px; }
.chart-head h3 { margin: 0; }
.legend { display: flex; flex-wrap: wrap; gap: 10px; color: var(--subtext0); font-size: 0.72rem; align-items: center; }
.dot { width: 8px; height: 8px; border-radius: 50%; display: inline-block; margin-right: 3px; }
.dot.lavender { background: var(--lavender); }
.dot.sky { background: var(--sky); }
.dot.peach { background: var(--peach); }
.dot.red { background: var(--red); }
.dot.yellow { background: var(--yellow); }
.dot.green { background: var(--green); }
canvas { width: 100%; height: 200px; display: block; }
.chart-empty { position: absolute; inset: 44px 12px 12px; display: grid; place-items: center; color: var(--overlay0); font-size: 0.82rem; pointer-events: none; }
.chart-empty.hidden { display: none; }
.split-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(300px, 1fr)); gap: 18px; }
.semantics-list { margin: 0; padding-left: 18px; color: var(--subtext1); font-size: 0.84rem; display: grid; gap: 5px; }
.table-wrap { overflow-x: auto; max-width: 100%; min-width: 0; }
table { width: 100%; border-collapse: collapse; font-size: 0.8rem; }
th, td { padding: 8px 10px; text-align: left; border-bottom: 1px solid rgba(88, 91, 112, 0.28); white-space: nowrap; }
th { color: var(--subtext0); font-weight: 650; font-size: 0.72rem; text-transform: uppercase; letter-spacing: 0.04em; }
td { font-variant-numeric: tabular-nums; }
tr:last-child td { border-bottom: 0; }
.export-row { display: flex; flex-wrap: wrap; gap: 10px; }
.button {
  display: inline-flex; align-items: center; justify-content: center; padding: 9px 14px; border-radius: 10px;
  background: var(--mauve); color: var(--crust); text-decoration: none; font-weight: 700; font-size: 0.82rem;
  border: 1px solid transparent;
}
.button:hover { filter: brightness(1.08); }
.button:focus-visible, a:focus-visible { outline: 2px solid var(--sky); outline-offset: 2px; }
.button.secondary { background: transparent; color: var(--subtext1); border-color: var(--surface1); }
.banner {
  background: rgba(243, 139, 168, 0.12); border: 1px solid rgba(243, 139, 168, 0.38);
  color: var(--maroon); border-radius: 12px; padding: 10px 14px; font-size: 0.84rem;
}
.banner.warn { background: rgba(249, 226, 175, 0.1); border-color: rgba(249, 226, 175, 0.32); color: var(--yellow); }
.banner.hidden { display: none; }
.footer {
  width: min(1500px, 100%); margin: 0 auto; padding: 4px clamp(14px, 2.5vw, 30px) 26px;
  display: flex; flex-wrap: wrap; gap: 8px; justify-content: space-between; color: var(--overlay0); font-size: 0.74rem;
}
@media (max-width: 720px) {
  .topbar { position: static; padding: 14px 12px; }
  .brand { min-width: 0; }
  .brand > div { min-width: 0; }
  .status-row { min-width: 0; }
  .layout { padding: 12px; gap: 12px; }
  .panel-head { align-items: flex-start; }
  .meta-line { gap: 4px 12px; }
  .status-grid { grid-template-columns: 1fr; }
  .metric-grid { grid-template-columns: 1fr; }
  .chart-grid { grid-template-columns: 1fr; }
  .device-grid { grid-template-columns: 1fr; }
  .split-grid { grid-template-columns: 1fr; }
  .kpi-grid { grid-template-columns: repeat(auto-fit, minmax(140px, 1fr)); }
  th, td { padding: 7px 8px; }
  .export-row .button { width: 100%; }
}
@media (prefers-reduced-motion: reduce) { * { scroll-behavior: auto; } }
)TST_ASSET";
}
std::string_view javascript() {
    return R"TST_ASSET((() => {
  'use strict';

  const POLL_MS = 1000;
  const HISTORY_EVERY = 3;
  const STALE_MS = 3000;
  let lastTelemetry = null;
  let lastHistory = null;
  let lastStats = null;
  let lastSuccessAt = 0;
  let failures = 0;
  let busy = false;
  let tickCount = 0;

  const $ = (id) => document.getElementById(id);

  function make(tag, className, text) {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text !== undefined && text !== null) node.textContent = String(text);
    return node;
  }
  function setText(id, value) {
    const node = $(id);
    if (node) node.textContent = value === undefined || value === null || value === '' ? '—' : String(value);
  }
  function setBadge(id, text, tone) {
    const node = $(id);
    if (!node) return;
    node.className = 'badge ' + (tone || 'neutral');
    node.textContent = text;
  }
  function clear(node) {
    if (!node) return;
    while (node.firstChild) node.removeChild(node.firstChild);
  }
  function finite(value) {
    return typeof value === 'number' && Number.isFinite(value);
  }
  function fmtNum(value, digits = 1, suffix = '') {
    if (!finite(value)) return '—';
    return value.toFixed(digits) + suffix;
  }
  function fmtInt(value) {
    if (!finite(value)) return '—';
    return Math.round(value).toLocaleString();
  }
  function fmtDuration(seconds) {
    if (!finite(seconds) || seconds < 0) return '—';
    const total = Math.floor(seconds);
    const hours = Math.floor(total / 3600);
    const minutes = Math.floor((total % 3600) / 60);
    const secs = total % 60;
    if (hours) return `${hours}h ${minutes}m ${secs}s`;
    if (minutes) return `${minutes}m ${secs}s`;
    return `${secs}s`;
  }
  function fmtTime(ms) {
    if (!finite(ms) || ms <= 0) return '—';
    try {
      return new Date(ms).toLocaleString();
    } catch (_) {
      return String(ms);
    }
  }
  function fmtEnergy(joules) {
    if (!finite(joules) || joules < 0) return '—';
    const wh = joules / 3600;
    if (wh >= 1000) return (wh / 1000).toFixed(2) + ' kWh';
    return wh.toFixed(1) + ' Wh';
  }
  function fmtCost(value, currency) {
    if (!finite(value)) return '—';
    return (currency || '') + (currency ? ' ' : '') + value.toFixed(4);
  }
  function fmtShortHash(value) {
    if (!value) return '—';
    const text = String(value);
    return text.length > 16 ? text.slice(0, 8) + '…' + text.slice(-6) : text;
  }
  function stateTone(state) {
    const value = String(state || '').toLowerCase();
    if (value === 'active' || value === 'synced' || value === 'armed' || value === 'online' || value === 'running') return 'good';
    if (value === 'paused' || value === 'backoff' || value === 'syncing' || value === 'recovering' || value === 'stopped') return 'warn';
    if (value === 'quarantined' || value === 'unavailable' || value === 'offline' || value === 'unreachable' || value === 'error') return 'bad';
    return 'neutral';
  }

  async function getJson(path) {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), 2500);
    try {
      const response = await fetch(path, {
        cache: 'no-store',
        credentials: 'omit',
        signal: controller.signal
      });
      if (!response.ok) throw new Error('HTTP ' + response.status);
      return await response.json();
    } finally {
      clearTimeout(timer);
    }
  }

  function showBanner(text, warn) {
    const banner = $('offline-banner');
    if (!banner) return;
    if (!text) {
      banner.className = 'banner hidden';
      banner.textContent = '';
      return;
    }
    banner.className = 'banner' + (warn ? ' warn' : '');
    banner.textContent = text;
  }

  function renderTelemetry(data, offline) {
    const t = data || {};
    const session = t.session || {};
    const aggregate = session.aggregate || {};
    const worker = t.worker || null;
    const boards = (worker && worker.boards) || {};
    const pool = (worker && worker.pool) || {};
    const shares = (worker && worker.shares) || {};
    const guardian = t.guardian || {};
    const watchdog = t.watchdog || {};
    const miner = t.miner || {};
    const node = t.node || null;
    const devices = worker && Array.isArray(worker.devices) ? worker.devices : [];
    const integrations = t.integrations || {};
    const now = Date.now();

    setBadge('conn-badge', offline ? 'offline' : 'online', offline ? 'bad' : 'good');
    if (offline) {
      setBadge('fresh-badge', 'stale · no connection', 'bad');
    } else if (!worker) {
      setBadge('fresh-badge', 'waiting for worker', 'neutral');
    } else if (session.worker_fresh) {
      setBadge('fresh-badge', session.worker_active ? 'fresh' : 'inactive', session.worker_active ? 'good' : 'neutral');
    } else {
      setBadge('fresh-badge', 'stale', 'warn');
    }
    if (node && node.enabled === false) setBadge('node-badge', 'node disabled', 'neutral');
    else if (!node) setBadge('node-badge', 'node unavailable', 'neutral');
    else if (node.available) setBadge('node-badge', 'node ' + (node.state || 'available'), stateTone(node.state));
    else setBadge('node-badge', 'node ' + (node.state || 'unreachable'), 'bad');
    setBadge('clock-badge', lastSuccessAt ? 'updated ' + new Date(lastSuccessAt).toLocaleTimeString() : '—', 'neutral');

    const firstDevice = devices[0] || {};
    setText('meta-profile', miner.profile || '—');
    setText('meta-engine', miner.engine || firstDevice.engine || '—');
    setText('meta-layout', miner.memory_layout || firstDevice.layout || '—');
    setText('meta-mode', miner.mode || (watchdog.enabled ? 'supervised' : 'direct'));
    setText('meta-session', session.state || '—');
    setText('meta-uptime', fmtDuration(session.uptime_seconds));

    const usefulRate = finite(aggregate.useful_graphs_per_second)
      ? aggregate.useful_graphs_per_second
      : worker && worker.throughput && worker.throughput.useful ? worker.throughput.useful.rolling_graphs_per_second : null;
    const solverRate = finite(aggregate.solver_graphs_per_second)
      ? aggregate.solver_graphs_per_second
      : worker && worker.throughput && worker.throughput.solver ? worker.throughput.solver.rolling_graphs_per_second : null;
    const rolling = worker && worker.throughput ? worker.throughput.rolling_seconds : null;
    setText('kpi-useful', fmtNum(usefulRate, 2, ' g/s'));
    setText('kpi-useful-sub', worker ? 'rolling window ' + fmtNum(rolling, 1, ' s') : 'no worker telemetry');
    setText('kpi-solver', fmtNum(solverRate, 2, ' g/s'));
    setText('kpi-solver-sub', worker ? 'includes superseded completions' : 'no worker telemetry');
    setText('kpi-power', fmtNum(boards.power_watts, 0, ' W'));
    setText('kpi-power-sub', finite(boards.power_watts) ? 'measured board power' : 'power unavailable');
    const efficiency = boards.rolling_useful_graphs_per_joule;
    setText('kpi-eff', fmtNum(efficiency, 3, ' g/J'));
    setText('kpi-eff-sub', finite(efficiency) ? fmtNum(efficiency * 3600000, 0, ' g/kWh') : 'efficiency unavailable');

    const energyComplete = aggregate.energy_complete === true && finite(aggregate.energy_joules);
    const coveredEnergy = finite(aggregate.board_energy_joules)
      ? aggregate.board_energy_joules
      : (energyComplete ? aggregate.energy_joules : null);
    const energyCoverage = aggregate.energy_coverage || (energyComplete ? 'complete' : coveredEnergy ? 'partial' : 'unavailable');
    const energySource = aggregate.energy_source || '';
    setText('kpi-energy', finite(coveredEnergy) ? fmtEnergy(coveredEnergy) : '—');
    setText('kpi-energy-sub', finite(coveredEnergy)
      ? `${energyCoverage} coverage · GPU board${energySource ? ' · ' + energySource : ''}`
      : 'incomplete / unavailable');

    const rate = lastHistory && lastHistory.electricity ? lastHistory.electricity.rate_per_kwh : null;
    const currency = lastHistory && lastHistory.electricity ? lastHistory.electricity.currency : '';
    if (finite(rate) && finite(coveredEnergy)) {
      const cost = (coveredEnergy / 3600000) * rate;
      setText('kpi-cost', fmtCost(cost, currency));
      setText('kpi-cost-sub', `${fmtNum(rate, 4, ' ' + (currency || '') + '/kWh')} · ${energyCoverage} GPU board`);
    } else {
      setText('kpi-cost', '—');
      setText('kpi-cost-sub', finite(rate) ? 'no covered board energy' : 'rate not configured');
    }

    const accepted = finite(aggregate.accepted) ? aggregate.accepted : shares.accepted;
    const submitted = finite(aggregate.submissions) ? aggregate.submissions : shares.submitted;
    setText('kpi-accepted', fmtInt(accepted) + ' / ' + fmtInt(submitted));
    setText('kpi-accepted-sub', 'pool-accepted shares');
    const rejected = finite(aggregate.rejected) ? aggregate.rejected : shares.rejected;
    const stale = finite(aggregate.stale) ? aggregate.stale : shares.stale;
    const lost = finite(aggregate.lost) ? aggregate.lost : shares.lost;
    setText('kpi-rejects', fmtInt(rejected) + ' / ' + fmtInt(stale) + ' / ' + fmtInt(lost));
    setText('kpi-rejects-sub', 'rejected / stale / lost');

    setBadge('guardian-state', guardian.state || 'disabled', stateTone(guardian.state || 'disabled'));
    const guardianBits = [];
    if (guardian.reason) guardianBits.push('reason: ' + guardian.reason);
    if (guardian.performance_degraded) guardianBits.push('performance degraded');
    setText('guardian-detail', guardianBits.join(' · ') || 'No active protection event');

    setBadge('watchdog-state', watchdog.enabled ? 'enabled' : 'disabled', watchdog.enabled ? 'good' : 'neutral');
    setText('watchdog-detail', `restarts ${fmtInt(watchdog.restarts)} · hangs ${fmtInt(watchdog.hangs)}`);

    setBadge('pool-state', worker ? (pool.state || 'unknown') : 'unavailable', stateTone(pool.state));
    if (worker) {
      const poolParts = [
        `endpoint #${finite(pool.endpoint_index) ? pool.endpoint_index : '—'}`,
        `connections ${fmtInt(pool.connections)}`,
        `reconnects ${fmtInt(pool.reconnects)}`,
        `failovers ${fmtInt(pool.failovers)}`,
        `latency ${fmtNum(pool.last_share_round_trip_ms, 0, ' ms')}`,
        `failures ${fmtInt(pool.failures)} · timeouts ${fmtInt(pool.timeouts)}`,
        `protocol ${fmtInt(pool.protocol_errors)} · auth ${fmtInt(pool.authentication_failures)}`
      ];
      const note = integrations.pool ? integrations.pool.note : '';
      setText('pool-detail', poolParts.join(' · ') + (note ? ' · ' + note : ''));
    } else {
      setText('pool-detail', 'No worker pool connection yet');
    }

    if (!node) {
      setBadge('node-state', 'unavailable', 'neutral');
      setText('node-detail', 'Node integration is not configured');
    } else if (node.enabled === false) {
      setBadge('node-state', 'disabled', 'neutral');
      setText('node-detail', node.last_error || 'Node monitoring disabled by configuration');
    } else {
      setBadge('node-state', node.available ? (node.state || 'available') : 'unreachable', stateTone(node.state));
      const nodeParts = [];
      nodeParts.push(`height ${fmtInt(node.height)} / ${fmtInt(node.target_height)}`);
      if (node.network && node.network.nettype) nodeParts.push(node.network.nettype);
      if (node.network && node.network.version) nodeParts.push('v' + node.network.version);
      if (node.difficulty) nodeParts.push('difficulty ' + node.difficulty);
      if (node.peers) nodeParts.push(`peers ${fmtInt(node.peers.outgoing)}/${fmtInt(node.peers.incoming)}`);
      if (node.last_error) nodeParts.push('error: ' + node.last_error);
      if (node.consecutive_failures) nodeParts.push(`failures ${node.consecutive_failures}`);
      if (node.stale) nodeParts.push('stale');
      setText('node-detail', nodeParts.join(' · '));
    }

    renderDevices(devices, offline, now);
    renderSemantics(worker, node);
    renderUnavailable(node, integrations, miner);
  }

  function metric(label, value) {
    const box = make('div', 'metric');
    box.appendChild(make('span', '', label));
    box.appendChild(make('strong', '', value));
    return box;
  }

  function renderDevices(devices, offline, now) {
    const container = $('devices');
    if (!container) return;
    clear(container);
    setText('devices-count', devices.length + (devices.length === 1 ? ' device' : ' devices'));
    if (!devices.length) {
      container.appendChild(make('p', 'muted', 'Waiting for device telemetry. Missing or unavailable devices are never replaced with zeros.'));
      return;
    }
    for (const device of devices) {
      const sampled = device.sampled_unix_ms;
      const stale = finite(sampled) && sampled > 0 && now - sampled > STALE_MS;
      const state = device.state || 'unknown';
      const card = make('article', 'device-card' + (stale || offline ? ' stale' : '') + (state === 'unavailable' ? ' unavailable' : ''));
      const head = make('div', 'device-head');
      const idBox = make('div');
      idBox.appendChild(make('div', 'device-id', device.id || device.pci || 'device-unknown'));
      idBox.appendChild(make('div', 'device-name', device.name || 'Unknown device'));
      head.appendChild(idBox);
      const tags = make('div', 'device-tags');
      tags.appendChild(make('span', 'badge ' + stateTone(state), state + (stale || offline ? ' · stale' : '')));
      if (device.guardian_state) tags.appendChild(make('span', 'badge ' + stateTone(device.guardian_state), 'guardian ' + device.guardian_state));
      if (device.fresh === false) tags.appendChild(make('span', 'badge warn', 'unavailable'));
      head.appendChild(tags);
      card.appendChild(head);

      const tags2 = make('div', 'device-tags');
      if (device.architecture) tags2.appendChild(make('span', 'badge info', device.architecture));
      if (device.engine) tags2.appendChild(make('span', 'badge mauve', device.engine));
      if (device.layout) tags2.appendChild(make('span', 'badge neutral', device.layout));
      if (device.uuid) tags2.appendChild(make('span', 'badge neutral', device.uuid));
      card.appendChild(tags2);

      const grid = make('div', 'metric-grid');
      const throughput = device.throughput || {};
      const useful = throughput.useful || {};
      const solver = throughput.solver || {};
      grid.appendChild(metric('Useful rate', fmtNum(useful.rolling_graphs_per_second, 2, ' g/s')));
      grid.appendChild(metric('Session rate', fmtNum(useful.cumulative_graphs_per_second, 2, ' g/s')));
      grid.appendChild(metric('Solver rate', fmtNum(solver.rolling_graphs_per_second, 2, ' g/s')));
      grid.appendChild(metric('Power', fmtNum(device.power_watts, 0, ' W')));
      grid.appendChild(metric('Core / hotspot / memory', `${fmtNum(device.core_temperature_c, 0, '°C')} / ${fmtNum(device.hotspot_temperature_c, 0, '°C')} / ${fmtNum(device.memory_temperature_c, 0, '°C')}`));
      grid.appendChild(metric('Utilization', fmtNum(device.utilization_percent, 0, '%')));
      grid.appendChild(metric('Clocks core / memory', `${fmtNum(device.core_clock_mhz, 0, ' MHz')} / ${fmtNum(device.memory_clock_mhz, 0, ' MHz')}`));
      grid.appendChild(metric('VRAM used / total', `${fmtNum(device.memory_used_gib, 1, ' GiB')} / ${fmtNum(device.memory_total_gib, 1, ' GiB')}`));
      grid.appendChild(metric('Efficiency', fmtNum(device.rolling_useful_graphs_per_joule, 3, ' g/J')));
      const deviceShares = device.shares || null;
      grid.appendChild(metric('Shares A / R / S', deviceShares ? `${fmtInt(deviceShares.accepted)} / ${fmtInt(deviceShares.rejected)} / ${fmtInt(deviceShares.stale)}` : 'unavailable'));
      card.appendChild(grid);

      const footer = [];
      if (device.guardian_reason) footer.push('guardian: ' + device.guardian_reason);
      footer.push('sampled ' + fmtTime(sampled));
      card.appendChild(make('div', 'device-footer', footer.join(' · ')));
      container.appendChild(card);
    }
  }

  function renderSemantics(worker, node) {
    const shares = (worker && worker.shares) || {};
    setText('sem-proofs', fmtInt(shares.verified_solutions));
    setText('sem-accepted', fmtInt(shares.accepted));
    const blocks = node && node.blocks ? node.blocks : null;
    const accepted = blocks && blocks.node_accepted ? blocks.node_accepted : null;
    setText('sem-node-blocks', accepted ? fmtInt(accepted.observed_total) : 'unavailable');
    setText('sem-threshold', node ? fmtInt(node.confirmation_threshold) : '—');
    const body = $('blocks-body');
    if (!body) return;
    clear(body);
    const observed = blocks && Array.isArray(blocks.observed) ? blocks.observed.slice().reverse() : [];
    if (!observed.length) {
      const row = make('tr');
      const cell = make('td', 'muted', blocks && blocks.candidates ? blocks.candidates.reason : 'Node integration disabled or no chain block observed yet');
      cell.colSpan = 5;
      row.appendChild(cell);
      body.appendChild(row);
      return;
    }
    for (const block of observed) {
      const row = make('tr');
      row.appendChild(make('td', '', fmtInt(block.height)));
      const hash = make('td', '', fmtShortHash(block.hash));
      if (block.hash) hash.title = block.hash;
      row.appendChild(hash);
      row.appendChild(make('td', '', fmtInt(block.confirmations)));
      const confirmed = make('td');
      confirmed.appendChild(make('span', 'badge ' + (block.confirmed ? 'good' : 'warn'), block.confirmed ? 'confirmed' : 'pending'));
      row.appendChild(confirmed);
      row.appendChild(make('td', '', block.difficulty || '—'));
      body.appendChild(row);
    }
  }

  function renderUnavailable(node, integrations, miner) {
    const list = $('unavailable-list');
    if (!list) return;
    clear(list);
    const items = [
      'Read-only dashboard: no pause/resume, shell commands, configuration mutation or hardware control.',
      'Block candidates: ' + ((node && node.blocks && node.blocks.candidates && node.blocks.candidates.reason) || 'not available from read-only pool/node interfaces'),
      'Multi-GPU mining: not implemented in this build; simulated N-device telemetry is display-only.'
    ];
    if (integrations && integrations.pool && integrations.pool.read_only_status_api === 'unavailable') {
      items.push('MicroPool read-only status API: unavailable; miner-observed pool connectivity and latency only.');
    }
    if (node && Array.isArray(node.unavailable)) {
      for (const item of node.unavailable) items.push('Node: ' + item.replaceAll('_', ' '));
    }
    if (miner && miner.history_enabled === false) items.push('Historical telemetry: disabled by configuration.');
    for (const item of items) list.appendChild(make('li', '', item));
  }

  function chartSeries(samples, getter) {
    const points = [];
    for (const sample of samples) {
      const value = getter(sample);
      if (finite(value)) points.push({ t: sample.t_unix_ms, v: value });
    }
    return points;
  }

  function drawChart(canvasId, emptyId, definitions, samples, unit) {
    const canvas = $(canvasId);
    const empty = $(emptyId);
    if (!canvas) return;
    const width = canvas.clientWidth || canvas.parentElement.clientWidth || 320;
    const height = 200;
    const dpr = window.devicePixelRatio || 1;
    canvas.width = Math.max(1, Math.round(width * dpr));
    canvas.height = Math.round(height * dpr);
    const ctx = canvas.getContext('2d');
    if (!ctx) return;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, width, height);
    const series = definitions.map((definition) => ({
      color: definition.color,
      points: chartSeries(samples || [], definition.getter)
    }));
    const all = series.flatMap((entry) => entry.points);
    if (!all.length) {
      if (empty) empty.classList.remove('hidden');
      return;
    }
    if (empty) empty.classList.add('hidden');
    const minT = Math.min(...all.map((p) => p.t));
    const maxT = Math.max(...all.map((p) => p.t));
    let minV = Math.min(...all.map((p) => p.v));
    let maxV = Math.max(...all.map((p) => p.v));
    if (minV === maxV) {
      const pad = Math.abs(minV) > 1 ? Math.abs(minV) * 0.1 : 1;
      minV -= pad;
      maxV += pad;
    } else {
      const pad = (maxV - minV) * 0.08;
      minV -= pad;
      maxV += pad;
    }
    const left = 44;
    const right = 10;
    const top = 10;
    const bottom = 24;
    const plotW = Math.max(10, width - left - right);
    const plotH = Math.max(10, height - top - bottom);
    const x = (t) => left + (maxT === minT ? plotW / 2 : ((t - minT) / (maxT - minT)) * plotW);
    const y = (v) => top + (1 - (v - minV) / (maxV - minV)) * plotH;

    ctx.strokeStyle = '#313244';
    ctx.lineWidth = 1;
    ctx.fillStyle = '#6c7086';
    ctx.font = '11px ui-sans-serif, system-ui, sans-serif';
    ctx.textAlign = 'right';
    ctx.textBaseline = 'middle';
    for (let i = 0; i <= 4; i++) {
      const value = minV + (maxV - minV) * (i / 4);
      const yy = top + plotH - (i / 4) * plotH;
      ctx.beginPath();
      ctx.moveTo(left, yy);
      ctx.lineTo(left + plotW, yy);
      ctx.stroke();
      ctx.fillText(value.toFixed(Math.abs(value) >= 100 ? 0 : 1), left - 6, yy);
    }
    ctx.textBaseline = 'alphabetic';
    ctx.textAlign = 'left';
    ctx.fillText(new Date(minT).toLocaleTimeString(), left, height - 6);
    ctx.textAlign = 'right';
    ctx.fillText(new Date(maxT).toLocaleTimeString(), left + plotW, height - 6);
    ctx.textAlign = 'left';
    ctx.fillStyle = '#6c7086';
    ctx.fillText(unit || '', left, 12);

    for (const entry of series) {
      if (!entry.points.length) continue;
      ctx.strokeStyle = entry.color;
      ctx.lineWidth = 2;
      ctx.lineJoin = 'round';
      ctx.lineCap = 'round';
      let started = false;
      let previous = null;
      for (const point of entry.points) {
        const px = x(point.t);
        const py = y(point.v);
        if (!started || (previous && point.t - previous.t > 15000)) {
          ctx.beginPath();
          ctx.moveTo(px, py);
          started = true;
        } else {
          ctx.lineTo(px, py);
        }
        previous = point;
      }
      ctx.stroke();
    }
  }

  function renderHistory() {
    const history = lastHistory;
    const samples = history && Array.isArray(history.samples) ? history.samples : [];
    const meta = $('history-meta');
    const coverage = $('coverage-detail');
    if (!history) {
      setText('history-meta', 'history unavailable');
      setText('coverage-detail', 'Historical telemetry requires statistics.persist and statistics.history_enabled.');
    } else {
      const coverageObj = history.coverage || {};
      const enabled = history.enabled ? 'enabled' : 'disabled';
      setText('history-meta', `${enabled} · ${fmtInt(samples.length)} samples${history.downsampled ? ' · downsampled' : ''}`);
      const parts = [];
      parts.push(`coverage ${fmtInt(coverageObj.first_unix_ms)} → ${fmtInt(coverageObj.last_unix_ms)}`);
      parts.push(`missing energy ${fmtInt(coverageObj.missing_energy_samples)} · power ${fmtInt(coverageObj.missing_power_samples)} · temp ${fmtInt(coverageObj.missing_temperature_samples)} · efficiency ${fmtInt(coverageObj.missing_efficiency_samples)}`);
      if (coverageObj.gap_count) parts.push(`gaps ${fmtInt(coverageObj.gap_count)}`);
      if (history.electricity) {
        const e = history.electricity;
        const covered = finite(e.board_energy_joules) ? e.board_energy_joules : null;
        if (finite(covered)) {
          const source = e.energy_source ? ` · ${e.energy_source}` : '';
          parts.push(`${e.energy_coverage || 'partial'} board energy ${fmtEnergy(covered)}${source}`);
          if (finite(e.energy_measured_joules)) parts.push(`measured ${fmtEnergy(e.energy_measured_joules)}`);
          if (finite(e.energy_estimated_joules)) parts.push(`estimated ${fmtEnergy(e.energy_estimated_joules)}`);
          if (finite(e.estimated_cost)) parts.push(`board cost ${fmtCost(e.estimated_cost, e.currency)}${e.energy_complete ? '' : ' (partial)'}`);
        } else {
          parts.push('board energy unavailable');
        }
      }
      setText('coverage-detail', parts.join(' · '));
    }
    const definitions = {
      rate: [
        { color: '#b4befe', getter: (s) => s.useful_gps },
        { color: '#89dceb', getter: (s) => s.solver_gps }
      ],
      power: [{ color: '#fab387', getter: (s) => s.power_watts }],
      temp: [
        { color: '#f38ba8', getter: (s) => s.core_temperature_c },
        { color: '#fab387', getter: (s) => s.hotspot_temperature_c },
        { color: '#f9e2af', getter: (s) => s.memory_temperature_c }
      ],
      eff: [{ color: '#a6e3a1', getter: (s) => s.efficiency_g_per_joule }]
    };
    drawChart('chart-rate', 'chart-rate-empty', definitions.rate, samples, 'g/s');
    drawChart('chart-power', 'chart-power-empty', definitions.power, samples, 'W');
    drawChart('chart-temp', 'chart-temp-empty', definitions.temp, samples, '°C');
    drawChart('chart-eff', 'chart-eff-empty', definitions.eff, samples, 'g/J');
  }

  function renderStats() {
    const stats = lastStats;
    const body = $('sessions-body');
    const lifetime = $('lifetime-summary');
    if (!body) return;
    clear(body);
    if (!stats || stats.available === false) {
      const row = make('tr');
      const cell = make('td', 'muted', (stats && stats.reason) || 'Persistent statistics disabled or unavailable');
      cell.colSpan = 9;
      row.appendChild(cell);
      body.appendChild(row);
      setText('lifetime-summary', '—');
      return;
    }
    const life = stats.lifetime || {};
    const lifeEnergy = finite(life.energy_covered_joules) ? life.energy_covered_joules : (life.energy_complete ? life.energy_joules : null);
    const lifeCoverage = life.energy_coverage || (life.energy_complete ? 'complete' : lifeEnergy ? 'partial' : 'unavailable');
    setText('lifetime-summary', `lifetime: ${fmtInt(life.sessions)} sessions · ${fmtInt(life.accepted)} accepted · ${fmtInt(life.graphs_completed)} graphs · ${finite(lifeEnergy) ? lifeCoverage + ' board energy ' + fmtEnergy(lifeEnergy) : 'board energy unavailable'}`);
    const rows = [];
    if (stats.open_session) rows.push(stats.open_session);
    if (Array.isArray(stats.sessions)) rows.push(...stats.sessions.slice().reverse());
    if (!rows.length) {
      const row = make('tr');
      const cell = make('td', 'muted', 'No sessions recorded yet');
      cell.colSpan = 9;
      row.appendChild(cell);
      body.appendChild(row);
      return;
    }
    for (const session of rows) {
      const row = make('tr');
      row.appendChild(make('td', '', session.id || '—'));
      row.appendChild(make('td', '', fmtTime(session.started_unix_ms)));
      row.appendChild(make('td', '', fmtTime(session.ended_unix_ms)));
      row.appendChild(make('td', '', session.reason || 'active'));
      row.appendChild(make('td', '', fmtInt(session.attempts)));
      row.appendChild(make('td', '', fmtInt(session.graphs_completed)));
      row.appendChild(make('td', '', `${fmtInt(session.accepted)} / ${fmtInt(session.rejected)} / ${fmtInt(session.stale)} / ${fmtInt(session.lost)}`));
      row.appendChild(make('td', '', fmtDuration(finite(session.mining_uptime_ms) ? session.mining_uptime_ms / 1000 : null)));
      const sessionEnergy = finite(session.energy_covered_joules) ? session.energy_covered_joules
        : (session.energy_complete ? session.energy_joules : null);
      const sessionCoverage = session.energy_coverage || (session.energy_complete ? 'complete' : sessionEnergy ? 'partial' : 'unavailable');
      row.appendChild(make('td', '', finite(sessionEnergy)
        ? fmtEnergy(sessionEnergy) + (sessionCoverage === 'complete' ? '' : ' (' + sessionCoverage + ')')
        : 'unavailable'));
      body.appendChild(row);
    }
  }

  function renderAll(offline) {
    renderTelemetry(lastTelemetry, offline);
    renderHistory();
    renderStats();
    setText('footer-updated', lastSuccessAt ? 'last update ' + new Date(lastSuccessAt).toLocaleTimeString() : 'waiting for data');
  }

  async function tick() {
    if (busy) return;
    busy = true;
    try {
      const telemetry = await getJson('/v1/telemetry');
      lastTelemetry = telemetry;
      lastSuccessAt = Date.now();
      failures = 0;
      showBanner('');
      if (tickCount % HISTORY_EVERY === 0 || !lastHistory) {
        try { lastHistory = await getJson('/v1/history'); } catch (_) { /* keep previous history */ }
      }
      if (tickCount % HISTORY_EVERY === 0 || !lastStats) {
        try { lastStats = await getJson('/v1/statistics'); } catch (_) { /* keep previous statistics */ }
      }
      renderAll(false);
    } catch (_) {
      failures += 1;
      showBanner(`Observatory API unreachable (${failures} failed poll${failures === 1 ? '' : 's'}). Showing last known sample as stale.`, true);
      renderAll(true);
    } finally {
      busy = false;
      tickCount += 1;
    }
  }

  window.addEventListener('resize', () => renderHistory());
  document.addEventListener('visibilitychange', () => { if (!document.hidden) tick(); });
  renderAll(false);
  tick();
  setInterval(tick, POLL_MS);
})();
)TST_ASSET";
}
std::string_view favicon_svg() {
    return R"TST_ASSET(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64">
  <rect width="64" height="64" rx="14" fill="#1e1e2e"/>
  <path d="M32 10 54 32 32 54 10 32Z" fill="none" stroke="#cba6f7" stroke-width="5"/>
  <circle cx="32" cy="32" r="7" fill="#a6e3a1"/>
</svg>
)TST_ASSET";
}
} // namespace tst::dashboard
