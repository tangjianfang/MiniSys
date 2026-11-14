# HTML 审核报表生成器（skill: minisys-cleanup）
# 用法:
#   python -I report_html.py --title "标题" --out "报表.html" --audit a.tsv [--audit b.tsv ...]
#     [--group-label "debug 构建目录"]
#
# 输入 TSV（audit 脚本的原生输出，自动识别两种列数）:
#   6 列: size\tfiles\ttype\tdate\t[SYS]\tpath   → 按 type 分组
#   5 列: size\tfiles\tdate\t[SYS]\tpath          → 单组（--group-label 命名）
#   首列不是数字时视为自定义分组: group\tsize\tfiles\tdate\t[SYS]\tpath
#
# 输出: 自包含 HTML——每行勾选框 + file:/// 链接（点击在资源管理器打开）
# + 分组全选 + 已选合计实时统计 + "导出删除请求文件"按钮（勾选后导出
# MiniSys delete 用的 request .txt）。[SYS] 系统保护区灰色不可选。
import argparse, html, os, time
from urllib.parse import quote

ap = argparse.ArgumentParser()
ap.add_argument('--title', required=True)
ap.add_argument('--out', required=True)
ap.add_argument('--audit', action='append', required=True)
ap.add_argument('--group-label', default='待审核项')
args = ap.parse_args()

rows = []   # (group, size, files, date, sys, path, type)
import json as _json
for tsv in args.audit:
    for line in open(tsv, encoding='utf-8'):
        parts = line.rstrip('\n').split('\t')
        if len(parts) < 5:
            continue
        first_is_num = parts[0].isdigit()
        typ = ''
        if len(parts) >= 7 and not first_is_num:
            # 自定义分组 7 列: group size files type date mark path
            g, size, files, typ, date, mark, p = parts[:7]
        elif len(parts) >= 6 and not first_is_num:
            # 自定义分组 6 列: group size files date mark path
            g, size, files, date, mark, p = parts[:6]
        elif len(parts) >= 6:
            # 原生 6 列: size files type date mark path（按 type 分组）
            size, files, g, date, mark, p = parts[:6]
            typ = g
        else:
            # 原生 5 列: size files date mark path（单组）
            size, files, date, mark, p = parts[:5]
            g = args.group_label
        rows.append((g, int(size), int(files), date, mark, p, typ))

# 2026-11-14 审计修订（R4）: 移除 v3.1 的"同目录折叠"块——它会把目录行与
# 文件行混并、并对嵌套混合目录产生重复行。v4 白名单制下散落中间文件
# 数量已很小（.obj/.ilk/.tlog 等），无需折叠；报表一行=一个真实可删单元。
rows = [(g, int_size, int_files, date, mark, p, typ, None)
        for (g, int_size, int_files, date, mark, p, typ) in rows]

TYPE_LABEL = {'int': '中间产物（可删）', 'product': '产物（保留）',
              'cmake': 'CMake 构建树', 'vsplat': 'VS 平台产物',
              'vscache': 'VS 缓存(.vs/ipch/obj)'}
groups = {}
for g, size, files, date, mark, p, typ, paths in rows:
    label = TYPE_LABEL.get(g, g)
    groups.setdefault(label, []).append((size, files, date, mark, p, typ, paths))

def fmt(b):
    for u, x in [('GB', 1 << 30), ('MB', 1 << 20), ('KB', 1 << 10)]:
        if b >= x:
            return f'{b/x:.2f} {u}'
    return f'{b} B'

def href(p):
    return 'file:///' + quote(p.replace('\\', '/'), safe='/:')

# 风险评估模型: 0=🟢低(纯缓存/一条命令重建) 1=🟡中(重建有代价) 2=🔴高(不建议删)
def risk_for(size, typ, date, path):
    try:
        age = (time.time() - time.mktime(time.strptime(date, '%Y-%m-%d'))) / 86400
    except Exception:
        age = 0
    pl = path.lower().rstrip('\\') + '\\'
    mb = size >> 20
    if typ == 'vscache':
        return 0, 'IDE/编译器缓存，打开工程自动重建'
    lvl, why = 0, []
    if 'coverage' in pl:
        lvl = max(lvl, 1)
        why.append('测试覆盖率产物，重建需重跑整个测试套件')
    if ('buildtrees' in pl or '\\vcpkg\\packages' in pl
            or 'vcpkg_installed' in pl):
        if mb >= 100:
            lvl = max(lvl, 1)
            why.append('vcpkg 第三方库构建树，重建需重新编译（分钟~小时级）')
        else:
            why.append('vcpkg 构建树，重装对应端口即可重建')
    seg = pl.split('\\')
    if any(s == 'release' or s == 'rel' for s in seg) and mb >= 50 and age <= 30:
        lvl = max(lvl, 1)
        why.append('Release 配置可能含可交付二进制，删前确认不再分发')
    if mb >= 500:
        lvl = max(lvl, 1)
        why.append('体积大，重建耗时长')
    if age <= 14:
        lvl = 2
        why.append('14 天内活跃开发，删除会打断当前调试与增量编译')
    if not why:
        why.append('标准构建输出，一条构建命令即可完全重建')
    return lvl, '；'.join(why)

RISK_BADGE = {0: '<span class="r0">🟢 低</span>',
              1: '<span class="r1">🟡 中</span>',
              2: '<span class="r2">🔴 高</span>'}

# ---- 顶部汇总（2026-11-14: 长报表先看结论再看明细）----
SUM_ORDER = ['P1', 'P2', 'P3']
def _grp_key(label):
    return label[:2] if label[:2] in SUM_ORDER else label

agg = {}
risk_cnt = {0: 0, 1: 0, 2: 0}
top5 = []
for glabel, items in groups.items():
    k = _grp_key(glabel)
    a = agg.setdefault(k, [0, 0, 0, 0, 0, 0, 0])
    for (size, files, date, mark, p, typ, paths) in items:
        a[0] += 1
        a[1] += size
        if '[SYS]' in mark or '[MIXED' in mark:
            a[6] += 1
        elif typ == 'product':
            a[4] += 1
            a[5] += size
        else:
            a[2] += 1
            a[3] += size
            lvl, _ = risk_for(size, typ, date, p)
            risk_cnt[lvl] += 1
            top5.append((size, p))
top5.sort(reverse=True)

total_del = sum(a[3] for a in agg.values())
total_keep = sum(a[5] for a in agg.values())
n_del = sum(a[2] for a in agg.values())

summary_rows = []
keys = [k for k in SUM_ORDER if k in agg] + [k for k in agg if k not in SUM_ORDER]
for k in keys:
    a = agg[k]
    pct = (a[3] / total_del * 100) if total_del else 0
    summary_rows.append(
        f'<tr><td>{html.escape(k)}</td><td class="num">{a[0]}</td>'
        f'<td class="num">{fmt(a[1])}</td>'
        f'<td class="num"><b>{a[2]}</b>（{fmt(a[3])}）</td>'
        f'<td class="num">{a[4]}（{fmt(a[5])}）</td>'
        f'<td class="num">{a[6]}</td>'
        f'<td class="barcell"><div class="fill" style="width:{pct:.0f}%"></div></td></tr>')
top5_html = ''.join(
    f'<li>{fmt(s)} — <a href="{href(p)}" target="_blank">{html.escape(p)}</a></li>'
    for s, p in top5[:5])
jump_html = ' · '.join(
    f'<a href="#sec{i}">{html.escape(g)}</a>'
    for i, g in enumerate(groups.keys()))
summary_html = f'''
<div class="summary">
<h2>总览</h2>
<table class="sum">
<tr><th>分组</th><th>总项数</th><th>总体积</th><th>可删（体积）</th>
<th>保留产物（体积）</th><th>禁选</th><th style="width:18%">占可删比</th></tr>
<tr class="total"><td><b>合计</b></td>
<td class="num"><b>{len(rows)}</b></td><td class="num">{fmt(total_del + total_keep)}</td>
<td class="num"><b>{n_del}</b>（{fmt(total_del)}）</td>
<td class="num">{sum(a[4] for a in agg.values())}（{fmt(total_keep)}）</td>
<td class="num">{sum(a[6] for a in agg.values())}</td><td></td></tr>
{chr(10).join(summary_rows)}
</table>
<p class="gmeta">风险分布（可删项）：🟢 低 {risk_cnt[0]} · 🟡 中 {risk_cnt[1]} ·
🔴 高 {risk_cnt[2]}　|　可删总量 <b>{fmt(total_del)}</b>
（勾选后见顶部实时合计）</p>
<details><summary>可删项 Top 5</summary><ol>{top5_html}</ol></details>
<p class="jumps">跳转：{jump_html}</p>
</div>'''

now = time.strftime('%Y-%m-%d %H:%M')
body = []
for gi, (glabel, items) in enumerate(groups.items()):
    # 组内按路径层级排序 —— 同项目/同前缀的目录聚簇，结构一目了然
    items.sort(key=lambda r: r[5].lower())
    gsize = sum(i[0] for i in items)
    gid = 'g' + str(abs(hash(glabel)) % 10**8)
    has_type = any(i[5] for i in items)
    type_th = '<th>类型</th>' if has_type else ''
    gdel = sum(i[0] for i in items
               if '[SYS]' not in i[4] and '[MIXED' not in i[4] and i[5] != 'product')
    body.append(f'<div class="grp" id="sec{gi}"><h2>{html.escape(glabel)}'
                f'<span class="gmeta">{len(items)} 项 · 可删 {fmt(gdel)} / 全部 {fmt(gsize)}</span>'
                f'<button onclick="toggleAll(\'{gid}\')">全选/全不选</button>'
                f'<button onclick="exportGroup(\'{gid}\',\'{html.escape(glabel, True)}\')">'
                f'导出本组请求</button></h2>')
    body.append(f'<table><tr><th>选</th><th>大小</th><th>文件数</th>{type_th}'
                f'<th>最后修改</th><th>风险</th>'
                f'<th>路径（点击打开资源管理器）</th></tr>')
    for i, (size, files, date, mark, p, typ, paths) in enumerate(items):
        # 禁选: 系统保护区 / 产物 / 含产物的整目录（MIXED 标记）
        syslocked = ('[SYS]' in mark or typ == 'product'
                     or '[MIXED' in mark)
        dis = 'disabled' if syslocked else ''
        cls = ' class="sys"' if syslocked else ''
        typ_td = f'<td class="num">{html.escape(TYPE_LABEL.get(typ, typ))}</td>' if has_type else ''
        lvl, why = risk_for(size, typ, date, p)
        if typ == 'product':
            why = '产物（最终成果），永不删除'
        elif '[MIXED' in mark:
            why = '目录内含 exe/dll/lib 等产物，整目录删除会连带产物；请改用 build_tree_audit 区分处理'
        body.append(
            f'<tr{cls}><td><input type="checkbox" data-g="{gid}" data-size="{size}" '
            f'data-path="{html.escape(p, True)}" onchange="rescan()" {dis}></td>'
            f'<td class="num">{fmt(size)}</td><td class="num">{files}</td>'
            f'{typ_td}'
            f'<td class="num">{date}</td>'
            f'<td>{RISK_BADGE[lvl]}</td>'
            f'<td><a href="{href(p)}" target="_blank">{html.escape(p)}</a>'
            f'<div class="why">{html.escape(why)}</div></td></tr>')
    body.append('</table></div>')

page = f'''<!DOCTYPE html><html lang="zh"><head><meta charset="utf-8">
<title>{html.escape(args.title)}</title><style>
body{{font-family:"Segoe UI","Microsoft YaHei",sans-serif;margin:24px;color:#222;background:#fafafa}}
h1{{font-size:20px}} h2{{font-size:16px;margin:18px 0 6px}}
.gmeta{{color:#666;font-weight:normal;margin-left:10px;font-size:13px}}
table{{border-collapse:collapse;width:100%;background:#fff}}
td,th{{border:1px solid #ddd;padding:5px 8px;font-size:13px}}
th{{background:#eef2f7;text-align:left}}
tr.sys{{color:#999;background:#f5f5f5}}
tr:hover{{background:#f0f6ff}}
a{{color:#0645ad;word-break:break-all;text-decoration:none}}
a:hover{{text-decoration:underline}}
.bar{{position:sticky;top:0;background:#fff;border:1px solid #ccc;padding:10px 14px;
border-radius:8px;display:flex;gap:16px;align-items:center;z-index:5}}
#total{{font-weight:bold;color:#b25000}}
button{{padding:4px 12px;cursor:pointer}}
#export{{background:#0067c0;color:#fff;border:0;border-radius:5px;padding:8px 18px}}
#export:disabled{{background:#ccc}}
.r0{{color:#1a7f37}} .r1{{color:#b25000}} .r2{{color:#c62828}}
.why{{color:#888;font-size:11px;margin-top:2px;word-break:break-all}}
.summary{{background:#fff;border:1px solid #c8d4e0;border-radius:8px;
padding:12px 16px;margin-bottom:18px}}
.summary h2{{margin:2px 0 8px}}
table.sum td,table.sum th{{font-size:12px}}
tr.total td{{background:#eef2f7;font-weight:bold}}
.barcell{{position:relative;background:#f0f2f5;height:16px}}
.fill{{background:#5aa2e8;height:16px;border-radius:2px}}
.jumps a{{margin-right:4px}}
details{{margin:6px 0}}
</style></head><body>
<h1>{html.escape(args.title)}</h1>
<p>勾选要删除的项 → 点「导出删除请求文件」→ 把导出的 .txt 交给 AI 执行
<code>MiniSys.exe delete &lt;文件&gt; --dry-run</code>（CLI 缓存内的路径）
或 <code>safe_delete.py</code>（构建树等缓存外路径）。
灰色行不可选：系统保护区 / 产物（最终成果）/ 含产物的整目录。
点击路径可在资源管理器中打开对应位置。</p>
{summary_html}
<div class="bar"><span>已选 <b id="count">0</b> 项</span>
<span>合计 <span id="total">0 B</span></span>
<button id="export" onclick="exportReq()" disabled>导出删除请求文件</button>
<button onclick="document.querySelectorAll('input[type=checkbox]').forEach(c=>c.checked=false);rescan()">清空勾选</button></div>
{chr(10).join(body)}
<p class="gmeta">生成于 {now} · minisys-cleanup skill · 只删勾选项；删除不可逆，执行前 AI 会先 dry-run</p>
<script>
function rescan() {{
  let n = 0, b = 0;
  document.querySelectorAll('input[type=checkbox]:checked').forEach(c => {{
    n++; b += +c.dataset.size;
  }});
  document.getElementById('count').textContent = n;
  document.getElementById('total').textContent = fmt(b);
  document.getElementById('export').disabled = (n === 0);
}}
function toggleAll(g) {{
  const boxes = document.querySelectorAll(`input[data-g="${{g}}"]`);
  const on = ![...boxes].every(c => c.checked);
  boxes.forEach(c => c.checked = on);
  rescan();
}}
function fmt(b) {{
  const u = [['GB',1<<30],['MB',1<<20],['KB',1<<10]];
  for (const [n, x] of u) if (b >= x) return (b/x).toFixed(2)+' '+n;
  return b + ' B';
}}
function exportReq() {{
  const paths = [...document.querySelectorAll('input[type=checkbox]:checked')]
    .map(c => c.dataset.path);
  if (!paths.length) {{ alert('请先勾选要删除的项'); return; }}
  const text = '# MiniSys 删除请求（用户在 HTML 报表中勾选）\\n'
    + '# 生成时间: ' + new Date().toLocaleString() + '\\n'
    + paths.join('\\n') + '\\n';
  const blob = new Blob([text], {{type:'text/plain'}});
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  a.download = 'minisys-request-' + new Date().toISOString().slice(0,10) + '.txt';
  a.click();
  alert('已导出 ' + paths.length + ' 项。把下载的文件路径交给 AI 执行:\\nMiniSys.exe delete <文件> --dry-run');
}}
function exportGroup(g, label) {{
  const boxes = [...document.querySelectorAll(`input[data-g="${{g}}"]:checked`)];
  if (!boxes.length) {{ alert('本组还没有勾选任何项（可先点「全选/全不选」）'); return; }}
  const paths = boxes.map(c => c.dataset.path);
  const text = `# MiniSys 删除请求（分组批量: ${{label}}）\\n`
    + '# 生成时间: ' + new Date().toLocaleString() + '\\n'
    + paths.join('\\n') + '\\n';
  const blob = new Blob([text], {{type:'text/plain'}});
  const a = document.createElement('a');
  a.href = URL.createObjectURL(blob);
  const safe = label.replace(/[^\\w\\u4e00-\\u9fa5-]+/g, '');
  a.download = `minisys-request-${{safe}}-${{new Date().toISOString().slice(0,10)}}.txt`;
  a.click();
  alert(`已导出本组 ${{paths.length}} 项（${{label}}）。把文件路径交给 AI 执行:\\nMiniSys.exe delete <文件> --dry-run`);
}}
</script></body></html>'''

with open(args.out, 'w', encoding='utf-8') as f:
    f.write(page)
print(f'HTML 报表 -> {args.out}（{len(rows)} 行, {len(groups)} 组, '
      f'可删 {fmt(total_del)} / 保留 {fmt(total_keep)}）')
# 生成后自动用默认浏览器打开
try:
    os.startfile(args.out)   # noqa: Windows 默认关联程序
except Exception as e:
    print(f'（自动打开失败: {e}，请手动打开报表）')
