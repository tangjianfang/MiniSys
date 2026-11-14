# VS/CMake 构建中间产物审核 v4（skill: minisys-cleanup）
# 用法: python -I build_tree_audit.py [输出文件]
#
# 安全模型（deny-by-default, 2026-11-14 审计修订）:
#   * 只有**白名单内**的文件/目录才可入删清单:
#       - 纯中间目录: CMakeFiles/ .vs/ ipch/ obj/ *.dir/ 且扫描确认零产物
#       - 中间文件扩展名白名单 INT_EXTS（.obj/.ilk/.tlog/...）
#       - 特例文件名: CMakeCache.txt（cmake 配置状态, 重新 configure 重建）
#   * 其余一切（未知扩展名/资源/字体/配置/.pdb/.lib）默认保留
#     —— 曾有版本把"非产物扩展名"当中间产物, 导致 assets\fonts\*.ttf
#        等随 exe 发布的资源进入可删清单（R1, 已修）。
#   * 产物(.exe/.dll/.lib/...) 永不入清单, 单独 product 行展示。
# 铁律沿用: node_modules 路径排除; [SYS] 只列不删。
import os, sys, time

out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    os.environ['TEMP'], 'minisys-buildtree-audit.txt')

SKIP_NAMES = {'$recycle.bin', 'system volume information', 'minisys.quarantine'}
PROTECTED = ('c:\\windows\\', 'c:\\program files\\', 'c:\\program files (x86)\\',
             'c:\\programdata\\')
NPM_MARKERS = ('\\node_modules\\', '\\.pnpm\\', '\\yarn\\cache\\',
               '\\npm-cache\\_npx\\')
VS_PLATFORMS = {'x64', 'x86', 'win32', 'arm', 'arm64'}
VENDORED_CACHE = {'.vs', 'ipch', 'obj'}
PRODUCT_EXTS = {'.exe', '.dll', '.lib', '.a', '.so', '.dylib', '.pyd',
                '.msi', '.appx', '.apk'}
# 中间文件白名单——只有这些扩展名的散落文件可删。
# 注意: .pdb/.exp/.map 保守起见**不在**白名单（可能是随产品分发的符号）。
INT_EXTS = {'.obj', '.o', '.pch', '.ipch', '.ilk', '.idb', '.iobj', '.ipdb',
            '.res', '.aps', '.ncb', '.tlog', '.lastbuildstate', '.recipe',
            '.ninja', '.ninja_log', '.ninja_deps', '.d', '.asm'}
INT_FILENAMES = {'cmakecache.txt'}   # 特例: 构建系统状态文件
INT_DIR_NAMES = {'cmakefiles', 'obj', '.vs', 'ipch'}

t0 = time.time()

def is_int_dir_name(name):
    low = name.lower()
    return low in INT_DIR_NAMES or low.endswith('.dir')

# ---- Pass A: 发现构建树 ----
trees = {}
stack = []
for d in os.listdir('C:\\'):
    p = os.path.join('C:\\', d)
    if os.path.isdir(p):
        stack.append((p, None))
while stack:
    cur, seen = stack.pop()
    try:
        entries = list(os.scandir(cur))
    except OSError:
        continue
    cur_low = cur.lower() + '\\'
    if any(m in cur_low for m in NPM_MARKERS):
        continue
    subdirs, proj_marker, cmake_marker = [], False, False
    for e in entries:
        try:
            st = e.stat(follow_symlinks=False)
        except OSError:
            continue
        if st.st_file_attributes & 0x400:
            continue
        low = e.name.lower()
        if e.is_dir(follow_symlinks=False):
            if low in SKIP_NAMES:
                continue
            subdirs.append(e.path)
        else:
            if low == 'cmakecache.txt':
                cmake_marker = True
            elif low.endswith(('.sln', '.vcxproj', '.csproj', '.fsproj')):
                proj_marker = True
    if seen is None and cmake_marker:
        trees[cur] = ['cmake', 0]
        seen = cur
    elif seen is None and proj_marker:
        for sp in subdirs:
            base = os.path.basename(sp).lower()
            if base in VS_PLATFORMS | VENDORED_CACHE and sp.lower() not in trees:
                trees[sp] = ['vs', 0]
    for sp in subdirs:
        stack.append((sp, seen))

# ---- Pass B: 逐树分类（白名单制）----
rows = []
for tree, (ttype, _) in trees.items():
    products = []      # (size, path)
    int_files = []     # (size, mtime, path) —— 白名单内的散落中间文件
    int_dirs = []      # (dir, size, count, newest) —— 零产物纯中间目录
    newest = 0

    for root, dirs, files in os.walk(tree):
        dirs[:] = [d for d in dirs
                   if d.lower() not in SKIP_NAMES
                   and not os.path.islink(os.path.join(root, d))]
        root_low = root.lower()
        if any(m in root_low + '\\' for m in NPM_MARKERS):
            dirs[:] = []
            continue
        rel_parts = root[len(tree):].lower().split('\\')
        pure = any(is_int_dir_name(part) for part in rel_parts[1:])
        if pure:
            # 整目录聚合——扫描确认零产物才入清单（否则降级继续逐文件）
            sub_products, sub_size, sub_count, sub_newest = 0, 0, 0, 0
            for r2, d2, f2 in os.walk(root):
                for f in f2:
                    try:
                        st = os.stat(os.path.join(r2, f))
                    except OSError:
                        continue
                    sub_count += 1
                    sub_size += st.st_size
                    if st.st_mtime > sub_newest:
                        sub_newest = st.st_mtime
                    if os.path.splitext(f)[1].lower() in PRODUCT_EXTS:
                        sub_products += 1
            if sub_products == 0:
                int_dirs.append((root, sub_size, sub_count, sub_newest))
                dirs[:] = []
                continue
            # 含产物的"纯中间名"目录 → 降级: 其中白名单文件仍可逐文件列,
            # 由下方通用逻辑在深入该目录时逐文件处理（不 prune）
        for f in files:
            fp = os.path.join(root, f)
            try:
                st = os.stat(fp)
            except OSError:
                continue
            if st.st_mtime > newest:
                newest = st.st_mtime
            ext = os.path.splitext(f)[1].lower()
            if ext in PRODUCT_EXTS:
                products.append((st.st_size, fp))
            elif ext in INT_EXTS or f.lower() in INT_FILENAMES:
                int_files.append((st.st_size, st.st_mtime, fp))
            # 其余扩展名（未知/资源/配置/符号）→ 默认保留, 不入任何清单

    if newest == 0:
        continue
    age = (time.time() - newest) / 86400
    if age > 30:   g = 'P1-优先清理（30-90 天未构建，最安全）'
    elif age >= 14: g = 'P2-可清理（14-30 天未构建）'
    else:           g = 'P3-活跃开发中（14 天内，默认保留）'

    for path, s, n, mt in sorted(int_dirs, key=lambda x: -x[1]):
        if s > 0:
            rows.append((g, s, n, 'int',
                         time.strftime('%Y-%m-%d', time.localtime(mt)), '', path))
    for s, mt, fp in int_files:
        rows.append((g, s, 1, 'int',
                     time.strftime('%Y-%m-%d', time.localtime(mt)), '', fp))
    if products:
        if len(products) <= 10:
            for s, fp in sorted(products, reverse=True):
                rows.append((g, s, 1, 'product',
                             time.strftime('%Y-%m-%d', time.localtime(
                                 os.stat(fp).st_mtime)), 'KEEP', fp))
        else:
            bydir = {}
            for s, fp in products:
                b = bydir.setdefault(os.path.dirname(fp), [0, 0])
                b[0] += s
                b[1] += 1
            for d, (s, n) in sorted(bydir.items(), key=lambda kv: -kv[1][0]):
                rows.append((g, s, n, 'product',
                             time.strftime('%Y-%m-%d', time.localtime(newest)),
                             'KEEP', d + '\\'))

rows.sort(key=lambda r: (r[0], r[6].lower()))
with open(out, 'w', encoding='utf-8') as f:
    for g, s, n, typ, date, mark, p in rows:
        f.write(f'{g}\t{s}\t{n}\t{typ}\t{date}\t{mark}\t{p}\n')

int_rows = [r for r in rows if r[3] == 'int']
tot = sum(r[1] for r in int_rows)
prod = sum(r[1] for r in rows if r[3] == 'product')
print(f'构建树 {len(trees)} 个: 中间产物 {len(int_rows)} 项 / {tot/2**30:.2f} GB（白名单可删），'
      f'产物 {prod/2**30:.2f} GB（保留）· 走查 {time.time()-t0:.0f}s -> {out}')
