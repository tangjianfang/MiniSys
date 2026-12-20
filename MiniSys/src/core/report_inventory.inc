R"MINISYS_HTML(// ---------- 单机清单报表 ----------
var INV_COLS = [
  { key: 'categoryLabel', label: '分类' },
  { key: 'name', label: '名称' },
  { key: 'version', label: '版本' },
  { key: 'publisher', label: '发布者' },
  { key: 'sizeBytes', label: '大小', num: true },
  { key: 'installDate', label: '安装日期' },
  { key: 'source', label: '来源' },
  { key: 'uninstall', label: '卸载方式' },
  { key: 'hints', label: '参考' },
  { key: 'location', label: '安装位置' }
];
function invSortValue(e, key) {
  var v = e[key];
  if (key === 'source') v = sourceText(e.sources);
  if (key === 'categoryLabel') v = e.categoryLabel || '';
  return (typeof v === 'number') ? v : String(v === undefined || v === null ? '' : v).toLowerCase();
}
function hintText(e) { return (e.hints || []).join(' '); }
function visibleInventoryRows() {
  var out = [], q = state.query, cat = state.category, i, e;
  for (i = 0; i < DATA.entries.length; i++) {
    e = DATA.entries[i];
    if (cat && e.category !== cat) continue;
    // The search also matches the 分类 label and the 参考 tags (v2.30).
    if (q && (e.name + ' ' + (e.publisher || '') + ' ' + (e.version || '') + ' ' + (e.location || '') +
              ' ' + (e.description || '') +
              ' ' + (e.categoryLabel || '') + ' ' + hintText(e)).toLowerCase().indexOf(q) < 0) continue;
    out.push(e);
  }
  out.sort(function (a, b) {
    var va = invSortValue(a, state.sort), vb = invSortValue(b, state.sort), c;
    c = (typeof va === 'number') ? va - vb : (va < vb ? -1 : va > vb ? 1 : 0);
    if (c === 0) c = invSortValue(a, 'name') < invSortValue(b, 'name') ? -1 : (invSortValue(a, 'name') > invSortValue(b, 'name') ? 1 : 0);
    return state.desc ? -c : c;
  });
  return out;
}
function renderInventoryTable() {
  while (tableHost.firstChild) tableHost.removeChild(tableHost.firstChild);
  var rows = visibleInventoryRows();
  if (!rows.length) { tableHost.appendChild(el('div', 'empty', '没有符合筛选条件的项。')); return; }
  var t = el('table', 'grid'), thead = el('thead'), hr = el('tr'), i;
  for (i = 0; i < INV_COLS.length; i++) (function (c) {
    var th = el('th', c.num ? 'num' : '', c.label);
    if (state.sort === c.key) th.textContent = c.label + (state.desc ? ' ▾' : ' ▴');
    th.onclick = function () {
      state.desc = (state.sort === c.key) ? !state.desc : (c.key === 'sizeBytes');
      state.sort = c.key;
      renderInventoryTable();
    };
    hr.appendChild(th);
  })(INV_COLS[i]);
  thead.appendChild(hr);
  t.appendChild(thead);
  var tbody = el('tbody');
  for (i = 0; i < rows.length; i++) {
    var e = rows[i], tr = el('tr'), td;
    tr.appendChild(el('td', 'cat', e.categoryLabel || e.category || ''));
    td = el('td');
    td.appendChild(el('div', 'name', e.name));
    var flags = [];
    if (e.isInbox) flags.push('系统自带');
    if (e.isUpdate) flags.push('更新');
    if (e.isJunction) flags.push('已迁移（Junction）');
    if (flags.length) td.appendChild(el('div', 'note', flags.join(' · ')));
    // v2.31: what the package manager says (first line only: the id, the summary), 100 characters at most.
    if (e.description) {
      var said = e.description.split('\n')[0];
      td.appendChild(el('div', 'note', said.length > 100 ? said.slice(0, 99) + '\u2026' : said));
    }
    tr.appendChild(td);
    tr.appendChild(el('td', 'mono nowrap', e.version || '—'));
    tr.appendChild(el('td', null, e.publisher || ''));
    tr.appendChild(el('td', 'num', sizeText(e.sizeBytes, e.sizeSource)));
    // v2.31: a fallback date (the install folder's creation, the key's last write) is marked ≈.
    var dateApprox = e.installDateSource === 'folder' || e.installDateSource === 'registryKey';
    var dateTd = el('td', 'nowrap' + (dateApprox ? ' approx' : ''), (dateApprox && e.installDate ? '≈ ' : '') + (e.installDate || ''));
    if (e.dateNote) dateTd.title = e.dateNote;
    tr.appendChild(dateTd);
    tr.appendChild(el('td', 'nowrap', sourceText(e.sources)));
    // v2.30: how it can be uninstalled, and the reference tags of the scan day.
    tr.appendChild(el('td', 'nowrap', e.uninstall || '—'));
    td = el('td', 'hints');
    if (e.hints && e.hints.length) {
      // Its own counter: this loop once reused `i`, the row's, and the table
      // never got past a row that had tags (every row has, after a scan).
      for (var k = 0; k < e.hints.length; k++) td.appendChild(el('span', 'tag', e.hints[k]));
    } else {
      td.textContent = '—';
    }
    tr.appendChild(td);
    tr.appendChild(el('td', 'path', e.location || ''));
    tbody.appendChild(tr);
  }
  t.appendChild(tbody);
  tableHost.appendChild(el('div', 'note', '显示 ' + rows.length + ' 项'));
  tableHost.appendChild(t);
}
function renderInventory() {
  var m = DATA.machine || {};
  document.title = '已安装软件分析报告 ' + (m.host || '');
  pageHead('已安装软件分析报告', (m.host || '') + '　·　生成于 ' + DATA.generatedAt + '　·　' + DATA.tool);
  var machines = el('div', 'machines');
  var side = { label: '本机', host: m.host || '', generatedAt: DATA.generatedAt, total: DATA.summary.total };
  side.machine = m;
  machines.appendChild(machineCard(side, null));
  app.appendChild(machines);

  var s = DATA.summary, kpis = el('div', 'kpis');
  function kpi(value, label, warn) {
    var box = el('div', 'kpi' + (warn ? ' warn' : ''));
    box.appendChild(el('div', 'v', value));
    box.appendChild(el('div', 'l', label));
    kpis.appendChild(box);
  }
  // v2.31: packages and extensions installed at run time are counted apart from the programs.
  kpi(String((s.total || 0) - (s.components || 0)), '已安装软件（项）');
  kpi(fmtBytes(s.totalBytes), '体积合计（≈ 为估算，其余为实测）');
  kpi((s.arp || 0) + ' / ' + (s.appx || 0) + (s.components ? ' / ' + s.components : ''),
      s.components ? '程序 / 商店 / 包与扩展' : '传统程序 / 商店应用');
  kpi(s.uncategorized || 0, '未分类（在软件清单页右键归类）', (s.uncategorized || 0) > 0);
  // The packages' size is the programs' alone otherwise.
  if (s.components) kpi(fmtBytes(s.componentBytes || 0), '包与扩展体积');
  app.appendChild(kpis);

  var cats = s.byCategory || [];
  var grid = el('div', 'machines');
  var catCard = el('div', 'card'), pubCard = el('div', 'card');
  catCard.style.flex = pubCard.style.flex = '1 1 380px';
  catCard.appendChild(el('h2', null, '分类分布'));
  pubCard.appendChild(el('h2', null, '发布者 Top'));
  var max = 1, i;
  for (i = 0; i < cats.length; i++) if (cats[i].count > max) max = cats[i].count;
  var bars = el('ul', 'bars');
  cats.forEach(function (cat) {
    var li = el('li'), link = el('a', null, cat.label);
    link.href = '#';
    link.onclick = function (ev) { ev.preventDefault(); state.category = (state.category === cat.id ? '' : cat.id); render(); };
    li.appendChild(link);
    var track = el('div', 'track'), fill = el('div', 'fill');
    fill.style.width = Math.round(cat.count * 100 / max) + '%';
    track.appendChild(fill);
    li.appendChild(track);
    li.appendChild(el('span', 'num', cat.count + ' 项'));
    li.appendChild(el('span', 'num', fmtBytes(cat.bytes)));
    bars.appendChild(li);
  });
  catCard.appendChild(bars);
  var pubs = s.topPublishers || [], pt = el('table', 'grid');
  var pthead = el('thead'), phr = el('tr');
  ['发布者', '项数', '体积'].forEach(function (h, idx) { phr.appendChild(el('th', idx ? 'num' : 'nosort', h)); });
  pthead.appendChild(phr);
  pt.appendChild(pthead);
  var ptbody = el('tbody');
  pubs.forEach(function (p) {
    var tr = el('tr');
    tr.appendChild(el('td', null, p.label || '（未登记）'));
    tr.appendChild(el('td', 'num', p.count));
    tr.appendChild(el('td', 'num', fmtBytes(p.bytes)));
    ptbody.appendChild(tr);
  });
  pt.appendChild(ptbody);
  pubCard.appendChild(pt);
  grid.appendChild(catCard);
  grid.appendChild(pubCard);
  app.appendChild(grid);

  var controls = el('div', 'controls');
  searchBox = el('input');
  searchBox.type = 'search';
  searchBox.placeholder = '搜索名称 / 发布者 / 说明 / 安装位置';
  searchBox.value = state.query;
  searchBox.oninput = function () { state.query = this.value.toLowerCase(); renderInventoryTable(); };
  var catSel = el('select');
  catSel.appendChild(new Option('全部分类', ''));
  cats.forEach(function (cat) { catSel.appendChild(new Option(cat.label, cat.id)); });
  catSel.value = state.category;
  catSel.onchange = function () { state.category = this.value; renderInventoryTable(); };
  controls.appendChild(searchBox);
  controls.appendChild(catSel);
  controls.appendChild(el('span', 'note', '体积的“≈”是登记值：注册表登记的估算值，或 Python 包安装记录（RECORD）里各文件大小的合计；其余为磁盘实测。安装日期的“≈”来自安装目录的创建时间或注册表项的写入时间'));
  app.appendChild(controls);
  app.appendChild(tableHost);
  renderInventoryTable();
  app.appendChild(el('p', 'foot', '清单来源：注册表 Uninstall 项（64 位 / 32 位 / 当前用户）、当前用户的商店应用（MSIX），以及运行时安装的包与扩展（VS Code 扩展目录、各包管理器的全局目录、各 Python 的 site-packages 与 uv 工具、浏览器的用户配置）。隐藏的系统组件未计入。'));
}

function render() {
  while (app.firstChild) app.removeChild(app.firstChild);
  if (DATA.kind === 'compare') renderCompare(); else renderInventory();
}
render();
})();
</script>
</body>
</html>
)MINISYS_HTML"
