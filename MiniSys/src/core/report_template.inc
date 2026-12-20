R"MINISYS_HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>MiniSys 报表</title>
<style>
:root{--accent:#0067c0;--ink:#1a1a1a;--muted:#5a5a5a;--line:#dcdcdf;
--miss:#c62828;--ver:#b25000;--extra:#1a7f37;--ok:#4a6b8a;--skip:#9a9a9e}
*{box-sizing:border-box}
body{margin:0;padding:20px 24px 40px;color:var(--ink);background:#fafafa;
font:13px/1.5 "Segoe UI","Microsoft YaHei",sans-serif}
h1{font-size:20px;margin:0 0 2px}
h2{font-size:15px;margin:18px 0 8px}
.sub{color:var(--muted);margin:0 0 14px}
.card{background:#fff;border:1px solid #c8d4e0;border-radius:8px;padding:12px 16px;margin-bottom:14px}
.card h2{margin:0 0 8px}
.catgrid{display:grid;grid-template-columns:repeat(auto-fill,minmax(236px,1fr));gap:6px}
.cattile{border:1px solid var(--line);border-radius:6px;padding:5px 10px;background:#fff;cursor:pointer}
.cattile:hover{border-color:var(--accent)}
.cattile.on{border-color:var(--accent);background:#e8f1fb}
.cattile .t{font-weight:600}
.cattile .d{color:var(--muted);font-variant-numeric:tabular-nums}
.cattile .miss{color:var(--miss);font-weight:600}
.cattile .ver{color:var(--ver);font-weight:600}
.cattile .extra{color:var(--extra);font-weight:600}
.card .note{margin:8px 0 0}
.machines{display:flex;gap:14px;flex-wrap:wrap;margin-bottom:14px}
.machine{flex:1 1 340px;background:#fff;border:1px solid #c8d4e0;border-radius:8px;padding:12px 16px}
.machine .tag{display:inline-block;font-size:11px;padding:1px 8px;border-radius:10px;background:#e8f1fb;color:#005ab4;margin-right:6px}
.machine .host{font-weight:bold;font-size:15px}
.machine table{margin-top:6px;border-collapse:collapse}
.machine td{padding:1px 10px 1px 0;vertical-align:top;border:0}
.machine td:first-child{color:var(--muted);white-space:nowrap}
.machine tr.diff td:last-child{color:var(--ver);font-weight:bold}
.kpis{display:flex;gap:12px;flex-wrap:wrap;margin-bottom:14px}
.kpi{flex:1 1 150px;background:#fff;border:1px solid #c8d4e0;border-radius:8px;padding:10px 14px}
.kpi .v{font-size:22px;font-weight:bold;line-height:1.2}
.kpi .v small{font-size:12px;font-weight:normal;color:var(--muted)}
.kpi .l{color:var(--muted)}
.kpi.warn .v{color:var(--ver)}
.chips{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin:0 0 14px}
.chip{border:1px solid #c6ccd4;background:#fff;border-radius:16px;padding:4px 12px;font:inherit;cursor:pointer;color:var(--ink)}
.chip b{font-size:14px;margin-right:4px}
.chip.on{background:var(--accent);border-color:var(--accent);color:#fff}
.chip.missing b{color:var(--miss)}
.chip.version b{color:var(--ver)}
.chip.extra b{color:var(--extra)}
.chip.matched b{color:var(--ok)}
.chip.skipped{color:var(--skip)}
.chip.on b{color:#fff}
table.grid{border-collapse:collapse;width:100%;background:#fff}
.grid th,.grid td{border:1px solid var(--line);padding:5px 8px;text-align:left;vertical-align:top}
.grid th{background:#eef2f7;white-space:nowrap;cursor:pointer;user-select:none}
.grid th.nosort{cursor:default}
.grid td.num,.grid th.num{text-align:right;font-variant-numeric:tabular-nums;white-space:nowrap;width:9%}
.grid td.cat,.grid td.nowrap{white-space:nowrap}
.grid tbody tr:hover td{background:#f0f6ff}
.grid tbody tr.done .name{color:var(--skip);text-decoration:line-through}
.grid tfoot td{background:#eef2f7;font-weight:bold}
.grid td.tight{width:30px;text-align:center}
.bars{list-style:none;margin:0;padding:0}
.bars li{display:grid;grid-template-columns:120px 1fr 52px 80px;align-items:center;gap:10px;padding:3px 0}
.bars .track{background:#eef0f3;border-radius:3px;height:14px;overflow:hidden}
.bars .fill{height:14px;background:#5aa2e8;border-radius:3px;min-width:2px}
.bars .num{font-variant-numeric:tabular-nums;text-align:right;color:var(--muted)}
.badge{display:inline-block;border-radius:4px;padding:1px 7px;font-size:12px;white-space:nowrap}
.badge.missing{background:#fdecea;color:var(--miss)}
.badge.version{background:#fdf0e3;color:var(--ver)}
.badge.extra{background:#e8f5ec;color:var(--extra)}
.badge.matched{background:#eef2f7;color:var(--ok)}
.badge.skipped{background:#f2f2f3;color:var(--skip)}
.controls{display:flex;gap:10px;align-items:center;flex-wrap:wrap;margin:0 0 10px}
.controls input[type=search],.controls select{font:inherit;padding:4px 8px;border:1px solid #c6ccd4;border-radius:4px;background:#fff}
.controls input[type=search]{min-width:260px}
.btn{font:inherit;padding:5px 12px;border:1px solid #c6ccd4;background:#fff;border-radius:4px;cursor:pointer}
.btn.primary{background:var(--accent);border-color:var(--accent);color:#fff}
.btn:hover{filter:brightness(.96)}
.name{font-weight:600}
.path{color:#8a8a8e;font-size:11px;word-break:break-all}
.note{color:var(--muted);font-size:12px}
.note.warn{color:var(--ver)}
.mono{font-family:Consolas,"Courier New",monospace;font-size:12px}
.hints{min-width:180px;max-width:280px;white-space:normal}
.tag{display:inline-block;margin:0 4px 2px 0;padding:0 5px;border-radius:8px;background:#eef0f3;color:#333;font-size:11px;line-height:16px}
a{color:#0645ad;text-decoration:none}
a:hover{text-decoration:underline}
.empty{color:var(--muted);padding:18px;text-align:center;background:#fff;border:1px dashed var(--line);border-radius:6px}
.foot{color:var(--muted);font-size:12px;margin-top:16px}
@media print{
body{background:#fff;padding:0}
.chips,.controls,.btn{display:none}
.card,.machine,.kpi{break-inside:avoid}
table.grid{font-size:11px}
.badge{border:1px solid currentColor}
}
</style>
</head>
<body>
<div id="app"></div>
<script>
(function () {
'use strict';
var DATA = /*__MINISYS_DATA__*/null;
var app = document.getElementById('app');
if (!DATA || !DATA.kind) { app.textContent = '报告缺少数据。'; return; }

// ---------- 状态与常量 ----------
var STATUS = {
  MISSING: { label: '缺失', cls: 'missing', help: '旧电脑有、新电脑没有——需要在新电脑上安装' },
  PARTIAL: { label: '部分缺失', cls: 'missing', help: '同一软件装了多个版本，新电脑只装了其中一部分' },
  VERSION: { label: '版本不同', cls: 'version', help: '两边都装了，但版本不一致' },
  EXTRA:   { label: '新增', cls: 'extra', help: '只有新电脑有' },
  MATCHED: { label: '一致', cls: 'matched', help: '两边都有，版本相同' },
  SKIPPED: { label: '不参与核对', cls: 'skipped', help: '系统自带应用或更新补丁，默认不核对' }
};
var STATUS_ORDER = ['MISSING', 'PARTIAL', 'VERSION', 'EXTRA', 'MATCHED', 'SKIPPED'];
var ACTIONABLE = { MISSING: 1, PARTIAL: 1, VERSION: 1 };
var SOURCE_LABEL = { Arp64: '系统(64位)', Arp32: '系统(32位)', ArpUser: '当前用户', Appx: '商店应用',
  // v2.31: packages and extensions installed at run time
  VscodeExt: 'VS Code 扩展', NpmGlobal: 'npm 全局', PnpmGlobal: 'pnpm 全局', YarnGlobal: 'yarn 全局',
  BunGlobal: 'bun 全局', PythonPkg: 'Python 包', UvTool: 'uv 工具', BrowserExt: '浏览器扩展' };
var SIZE_MARK = { Estimated: '≈ ', Measured: '', Unknown: '' };

// ---------- 基础工具 ----------
// 所有来自清单的文本都经 textContent 写入，名称或路径不会被当成 HTML 解释。
function el(tag, cls, text) {
  var e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text !== undefined && text !== null) e.textContent = String(text);
  return e;
}
function fmtBytes(b) {
  if (!b || b <= 0) return '—';
  var u = [['GB', 1073741824], ['MB', 1048576], ['KB', 1024]];
  for (var i = 0; i < u.length; i++) if (b >= u[i][1]) return (b / u[i][1]).toFixed(2) + ' ' + u[i][0];
  return b + ' B';
}
function fmtGb(b) { return b ? (b / 1073741824).toFixed(0) + ' GB' : '—'; }
function safeUrl(u) { return /^https?:\/\//i.test(u || '') ? u : ''; }
function sourceText(sources) {
  var out = [], i;
  for (i = 0; i < (sources || []).length; i++) {
    var l = SOURCE_LABEL[sources[i]] || sources[i];
    if (out.indexOf(l) < 0) out.push(l);
  }
  return out.join('+') || '—';
}
function sizeText(bytes, source) {
  return bytes > 0 ? (SIZE_MARK[source] || '') + fmtBytes(bytes) : '—';
}
function versionsText(side) {
  if (!side) return '';
  var v = side.versions || [];
  return v.length ? v.join('、') : '（未登记版本）';
}

// ---------- 已处理勾选（localStorage）----------
var storeKey = 'minisys.migrate.done:' + (DATA.old ? DATA.old.host : '') + '>' + (DATA.new ? DATA.new.host : '');
var done = {};
try { done = JSON.parse(localStorage.getItem(storeKey) || '{}') || {}; } catch (e) { done = {}; }
function isDone(row) { return !!done[row.matchKey]; }
function setDone(row, on) {
  if (on) done[row.matchKey] = 1; else delete done[row.matchKey];
  try { localStorage.setItem(storeKey, JSON.stringify(done)); } catch (e) { /* 隐私模式：仅本次有效 */ }
}

var state = { status: null, category: '', query: '', todoOnly: false, sort: 'status', desc: false };
var tableHost = el('div');
var searchBox = null;

// ---------- 机器卡片 ----------
function machineTable(m, other) {
  var t = el('table');
  function row(label, value, otherValue) {
    var tr = el('tr');
    if (other && value !== '—' && value !== otherValue) tr.className = 'diff';
    tr.appendChild(el('td', null, label));
    tr.appendChild(el('td', null, value));
    t.appendChild(tr);
  }
  var drives = '', i, d;
  for (i = 0; i < (m.drives || []).length; i++) {
    d = m.drives[i];
    drives += (i ? '　' : '') + d.root + ' ' + fmtGb(d.totalBytes) + '（可用 ' + fmtGb(d.freeBytes) + '）';
  }
  var otherDrives = '';
  for (i = 0; i < ((other && other.drives) || []).length; i++) {
    d = other.drives[i];
    otherDrives += (i ? '　' : '') + d.root + ' ' + fmtGb(d.totalBytes) + '（可用 ' + fmtGb(d.freeBytes) + '）';
  }
  row('操作系统', m.osCaption ? m.osCaption + '　' + (m.osVersion || '') : '—',
      other ? (other.osCaption ? other.osCaption + '　' + (other.osVersion || '') : '—') : null);
  row('整机型号', m.model || '—', other ? (other.model || '—') : null);
  row('处理器', m.cpu || '—', other ? (other.cpu || '—') : null);
  row('内存', fmtBytes(m.ramBytes), other ? fmtBytes(other.ramBytes) : null);
  row('磁盘', drives || '—', other ? (otherDrives || '—') : null);
  return t;
}
function machineCard(side, other) {
  var box = el('div', 'machine');
  var head = el('div');
  head.appendChild(el('span', 'tag', side.label || '电脑'));
  head.appendChild(el('span', 'host', side.host || '（未知主机）'));
  if (side.live) head.appendChild(el('span', 'note', '　本机实时扫描'));
  box.appendChild(head);
  box.appendChild(el('div', 'note', '清单：' + (side.generatedAt || '—') + '　·　' + (side.total || 0) + ' 项'));
  box.appendChild(machineTable(side.machine || {}, other ? (other.machine || {}) : null));
  return box;
}
function pageHead(title, subText) {
  app.appendChild(el('h1', null, title));
  app.appendChild(el('p', 'sub', subText));
}

)MINISYS_HTML"
