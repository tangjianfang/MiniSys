R"MINISYS_HTML(// ---------- 迁移对比报表 ----------
function sortValue(r, key) {
  var o = r.old, n = r.new;
  switch (key) {
    case 'status': return STATUS_ORDER.indexOf(r.status);
    case 'category': return r.categoryLabel || '';
    case 'name': return (r.name || '').toLowerCase();
    case 'oldVersion': return versionsText(o);
    case 'newVersion': return versionsText(n);
    case 'publisher': return (r.publisher || '').toLowerCase();
    case 'oldBytes': return o ? (o.sizeBytes || 0) : 0;
    case 'oldDate': return o ? (o.installDate || '') : '';
  }
  return 0;
}
function compare(a, b, key) {
  var va = sortValue(a, key), vb = sortValue(b, key);
  if (typeof va === 'number') return va - vb;
  return va < vb ? -1 : va > vb ? 1 : 0;
}
function sortRows(rows) {
  rows.sort(function (a, b) {
    var c = compare(a, b, state.sort);
    if (c === 0) c = compare(a, b, 'status');
    if (c === 0) c = compare(a, b, 'name');
    return state.desc ? -c : c;
  });
}
function visibleCompareRows() {
  var out = [], q = state.query, cat = state.category, st = state.status, i, r;
  for (i = 0; i < DATA.rows.length; i++) {
    r = DATA.rows[i];
    if (st ? r.status !== st : r.status === 'SKIPPED') continue;
    if (cat && r.category !== cat) continue;
    if (state.todoOnly && (!ACTIONABLE[r.status] || isDone(r))) continue;
    if (q && (r.name + ' ' + (r.publisher || '')).toLowerCase().indexOf(q) < 0) continue;
    out.push(r);
  }
  sortRows(out);
  return out;
}
var COMPARE_COLS = [
  { key: '', label: '✓', cls: 'tight' },
  { key: 'status', label: '状态' },
  { key: 'category', label: '分类' },
  { key: 'name', label: '名称 / 备注' },
  { key: 'oldVersion', label: '旧机版本' },
  { key: 'newVersion', label: '新机版本' },
  { key: 'publisher', label: '发布者' },
  { key: 'oldBytes', label: '旧机体积', num: true },
  { key: 'oldDate', label: '旧机安装日期' }
];
function renderCompareTable() {
  while (tableHost.firstChild) tableHost.removeChild(tableHost.firstChild);
  var rows = visibleCompareRows();
  if (!rows.length) {
    tableHost.appendChild(el('div', 'empty', '没有符合筛选条件的项。'));
    return;
  }
  var t = el('table', 'grid'), thead = el('thead'), hr = el('tr'), i;
  for (i = 0; i < COMPARE_COLS.length; i++) (function (c) {
    var th = el('th', (c.num ? 'num' : '') + (c.key ? '' : ' nosort'), c.label);
    if (c.key) {
      if (state.sort === c.key) th.textContent = c.label + (state.desc ? ' ▾' : ' ▴');
      th.onclick = function () {
        state.desc = (state.sort === c.key) ? !state.desc : (c.key === 'oldBytes');
        state.sort = c.key;
        renderCompareTable();
      };
    }
    hr.appendChild(th);
  })(COMPARE_COLS[i]);
  thead.appendChild(hr);
  t.appendChild(thead);
  var tbody = el('tbody');
  for (i = 0; i < rows.length; i++) tbody.appendChild(compareRow(rows[i]));
  t.appendChild(tbody);
  tableHost.appendChild(el('div', 'note', '显示 ' + rows.length + ' 项'));
  tableHost.appendChild(t);
}
function compareRow(r) {
  var tr = el('tr'), o = r.old, n = r.new, td, i;
  // ✓
  td = el('td', 'tight');
  if (ACTIONABLE[r.status]) {
    var cb = el('input');
    cb.type = 'checkbox';
    cb.checked = isDone(r);
    cb.title = '已在新电脑上处理';
    cb.onchange = function () {
      setDone(r, this.checked);
      this.parentNode.parentNode.className = this.checked ? 'done' : '';
    };
    td.appendChild(cb);
  }
  if (isDone(r)) tr.className = 'done';
  tr.appendChild(td);
  // 状态
  td = el('td');
  td.appendChild(el('span', 'badge ' + STATUS[r.status].cls, STATUS[r.status].label));
  tr.appendChild(td);
  tr.appendChild(el('td', 'cat', r.categoryLabel || r.category || ''));
  // 名称 / 备注
  td = el('td');
  td.appendChild(el('div', 'name', r.name || r.matchKey));
  var url = safeUrl(o && o.url);
  if (url) {
    var a = el('a', null, '官网');
    a.href = url;
    a.target = '_blank';
    a.rel = 'noopener noreferrer';
    td.appendChild(a);
  }
  if (o && o.location) td.appendChild(el('div', 'path', o.location));
  if (r.note) td.appendChild(el('div', 'note' + (r.noteWarn ? ' warn' : ''), r.note));
  tr.appendChild(td);
  tr.appendChild(el('td', 'mono', versionsText(o)));
  tr.appendChild(el('td', 'mono', versionsText(n)));
  tr.appendChild(el('td', null, r.publisher || ''));
  td = el('td', 'num', o ? sizeText(o.sizeBytes, o.sizeSource) : '');
  tr.appendChild(td);
  tr.appendChild(el('td', null, (o && o.installDate) || ''));
  return tr;
}
function csvCell(s) {
  s = String(s === undefined || s === null ? '' : s);
  return /[",\r\n]/.test(s) ? '"' + s.replace(/"/g, '""') + '"' : s;
}
function exportCsv() {
  var lines = [['状态', '分类', '名称', '旧机版本', '新机版本', '发布者', '旧机体积(MB)', '旧机安装日期', '备注', '官网', '已处理']];
  var rows = [];
  var i, r;
  for (i = 0; i < DATA.rows.length; i++) if (ACTIONABLE[DATA.rows[i].status]) rows.push(DATA.rows[i]);
  sortRows(rows);
  for (i = 0; i < rows.length; i++) {
    r = rows[i];
    lines.push([STATUS[r.status].label, r.categoryLabel, r.name, versionsText(r.old), versionsText(r.new),
      r.publisher || '', r.old ? Math.round((r.old.sizeBytes || 0) / 1048576) : '',
      (r.old && r.old.installDate) || '', r.note || '', safeUrl(r.old && r.old.url), isDone(r) ? '是' : '']);
  }
  var text = '\uFEFF' + lines.map(function (l) { return l.map(csvCell).join(','); }).join('\r\n');
  var blob = new Blob([text], { type: 'text/csv;charset=utf-8' });
  var a = el('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'MiniSys-迁移待办-' + (DATA.old.host || 'old') + '-to-' + (DATA.new.host || 'new') + '.csv';
  document.body.appendChild(a);
  a.click();
  document.body.removeChild(a);
}
function renderCompare() {
  document.title = '换机迁移核对报告 ' + (DATA.old.host || '') + ' → ' + (DATA.new.host || '');
  pageHead('换机迁移核对报告', '生成于 ' + DATA.generatedAt + '　·　' + DATA.tool + '　·　逐项核对结果见下表，点状态或分类可筛选');
  var machines = el('div', 'machines');
  machines.appendChild(machineCard(DATA.old, DATA.new));
  machines.appendChild(machineCard(DATA.new, DATA.old));
  app.appendChild(machines);

  // KPI：状态筛选条
  var chips = el('div', 'chips'), i;
  chips.appendChild(el('span', 'note', '核对结果（点击筛选）：'));
  for (i = 0; i < STATUS_ORDER.length; i++) (function (key) {
    var n = DATA.summary[key.toLowerCase()] || 0;
    if (!n) return;
    var b = el('button', 'chip ' + STATUS[key].cls + (state.status === key ? ' on' : ''));
    b.title = STATUS[key].help;
    b.appendChild(el('b', null, n));
    b.appendChild(document.createTextNode(STATUS[key].label));
    b.onclick = function () { state.status = (state.status === key ? null : key); render(); };
    chips.appendChild(b);
  })(STATUS_ORDER[i]);
  app.appendChild(chips);

  // 分类分布：one compact tile per category — the per-item table is what the
  // user came for, so this must not push it below the fold.
  var cats = DATA.summary.byCategory || [];
  if (cats.length) {
    var CAT_CLS = { missing: 'miss', partial: 'miss', version: 'ver', extra: 'extra' };
    var CAT_PARTS = [['missing', '缺失'], ['partial', '部分缺失'], ['version', '版本不同'], ['extra', '新增']];
    var catCard = el('div', 'card');
    catCard.appendChild(el('h2', null, '按分类看差异'));
    var grid = el('div', 'catgrid');
    var tot = { old: 0, new: 0, matched: 0, version: 0, partial: 0, missing: 0, extra: 0 };
    cats.forEach(function (cat) {
      for (var k in tot) tot[k] += cat[k] || 0;
      var tile = el('div', 'cattile' + (state.category === cat.id ? ' on' : ''));
      tile.title = '点击只看这个分类';
      tile.onclick = function () {
        state.category = (state.category === cat.id ? '' : cat.id);
        render();
      };
      var head = el('div');
      head.appendChild(el('span', 't', cat.label));
      head.appendChild(el('span', 'd', '　' + (cat.old || 0) + ' → ' + (cat.new || 0)));
      tile.appendChild(head);
      var line = el('div', 'd'), n = 0;
      CAT_PARTS.forEach(function (part) {
        var v = cat[part[0]] || 0;
        if (!v) return;
        if (n++) line.appendChild(document.createTextNode(' · '));
        line.appendChild(el('span', CAT_CLS[part[0]], part[1] + ' ' + v));
      });
      if (!n) line.textContent = '全部一致';
      tile.appendChild(line);
      grid.appendChild(tile);
    });
    catCard.appendChild(grid);
    catCard.appendChild(el('p', 'note', '合计：旧电脑 ' + tot.old + ' 项 → 新电脑 ' + tot.new + ' 项；一致 ' +
      tot.matched + '，缺失 ' + tot.missing + '，部分缺失 ' + tot.partial + '，版本不同 ' + tot.version +
      '，新增 ' + tot.extra + '。点分类可筛选'));
    app.appendChild(catCard);
  }

  // 筛选控件
  var controls = el('div', 'controls');
  searchBox = el('input');
  searchBox.type = 'search';
  searchBox.placeholder = '搜索名称 / 发布者';
  searchBox.value = state.query;
  searchBox.oninput = function () { state.query = this.value.toLowerCase(); renderCompareTable(); };
  var catSel = el('select');
  catSel.appendChild(new Option('全部分类', ''));
  cats.forEach(function (cat) { catSel.appendChild(new Option(cat.label, cat.id)); });
  catSel.value = state.category;
  catSel.onchange = function () { state.category = this.value; renderCompareTable(); };
  var todoLabel = el('label'), todo = el('input');
  todo.type = 'checkbox';
  todo.checked = state.todoOnly;
  todo.onchange = function () { state.todoOnly = this.checked; renderCompareTable(); };
  todoLabel.appendChild(todo);
  todoLabel.appendChild(document.createTextNode(' 只看未处理'));
  var exportBtn = el('button', 'btn primary', '导出待办清单（CSV）');
  exportBtn.onclick = exportCsv;
  controls.appendChild(searchBox);
  controls.appendChild(catSel);
  controls.appendChild(todoLabel);
  controls.appendChild(el('span', 'note', '勾选“✓”表示已在新电脑上安装到位，记录保存在本浏览器'));
  controls.appendChild(exportBtn);
  app.appendChild(controls);
  app.appendChild(tableHost);
  renderCompareTable();
  app.appendChild(el('p', 'foot', '状态口径：缺失 = 旧机有新机无；部分缺失 = 多版本只装了一部分；版本不同 = 两边版本号不一致；新增 = 仅新机有。系统自带应用与更新补丁默认不参与核对。'));
}

)MINISYS_HTML"
