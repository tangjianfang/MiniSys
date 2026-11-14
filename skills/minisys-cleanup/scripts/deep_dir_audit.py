# 全盘同名目录审核（skill: minisys-cleanup）
# 用法: python -I deep_dir_audit.py [目录名=debug] [输出文件]
#
# 单遍走查: 每个文件在遍历时直接计入其最内层的同名祖先目录（bucket 随栈
# 传递），得到每个目录的真实体积 + 最后活动时间, 按大小排序输出。
# 删除决策交给人/AI 审核（>90 天未动为候选）。
#
# 2026-11-13 误删教训（必须遵守）:
#   * node_modules / .pnpm / npm-cache / yarn 缓存路径下名为 debug 的目录
#     = npm 的 debug 日志库（依赖本体），不是构建目录 —— 永不入桶、不再深入;
#   * [SYS] 标记 Windows / Program Files / ProgramData —— 只列出, 不可删;
#   * 工具自带目录（如 Ghidra\Debug）是程序本体, 审核时人工排除。
# 2026-11-14 审计修订（R2）: 目录内含产物文件（exe/dll/lib...）时打
#   [MIXED-含产物] 标记 —— Debug/Release 目录里的 exe 也是产物, 整目录
#   删除会连产物一起删。报表端该标记行禁选; 需要清这类目录改用
#   build_tree_audit.py（区分中间产物与产物）。
import os, sys, time

name = (sys.argv[1] if len(sys.argv) > 1 else 'debug').lower()
out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
    os.environ['TEMP'], f'minisys-{name}-audit.txt')

SKIP_NAMES = {'$recycle.bin', 'system volume information', 'minisys.quarantine'}
PROTECTED = ('c:\\windows\\', 'c:\\program files\\', 'c:\\program files (x86)\\',
             'c:\\programdata\\')
NPM_PKG_MARKERS = ('\\node_modules\\', '\\.pnpm\\', '\\yarn\\cache\\',
                   '\\npm-cache\\_npx\\')
PRODUCT_EXTS = {'.exe', '.dll', '.lib', '.a', '.so', '.dylib', '.pyd',
                '.msi', '.appx', '.apk'}

buckets = {}   # dir -> [size, newest_mtime, file_count, product_count]
t0 = time.time()
stack = []
for d in os.listdir('C:\\'):
    p = os.path.join('C:\\', d)
    if os.path.isdir(p):
        stack.append((p, None))

while stack:
    cur, anc = stack.pop()
    try:
        entries = list(os.scandir(cur))
    except OSError:
        continue
    for e in entries:
        try:
            st = e.stat(follow_symlinks=False)
        except OSError:
            continue
        if st.st_file_attributes & 0x400:   # reparse point — never follow
            continue
        low = e.name.lower()
        if e.is_dir(follow_symlinks=False):
            if low in SKIP_NAMES:
                continue
            child_anc = anc
            if low == name:
                epath_low = e.path.lower() + '\\'
                if any(m in epath_low for m in NPM_PKG_MARKERS):
                    continue   # npm 包/缓存, 不是构建目录 — 不入桶不深入
                child_anc = e.path
                buckets.setdefault(e.path, [0, 0, 0, 0])
            stack.append((e.path, child_anc))
        elif anc is not None:
            b = buckets[anc]
            b[0] += st.st_size
            b[2] += 1
            if st.st_mtime > b[1]:
                b[1] = st.st_mtime
            if os.path.splitext(low)[1] in PRODUCT_EXTS:
                b[3] += 1

rows = sorted(((v[0], v[1], v[2], k, v[3]) for k, v in buckets.items()
               if v[0] > 0), reverse=True)
mixed = 0
with open(out, 'w', encoding='utf-8') as f:
    for size, mt, n, p, prods in rows:
        mark = '[SYS]' if p.lower().startswith(PROTECTED) else ''
        if prods and not mark:
            mark = f'[MIXED-含产物x{prods}]'
            mixed += 1
        f.write(f'{size}\t{n}\t'
                f'{time.strftime("%Y-%m-%d", time.localtime(mt))}\t{mark}\t{p}\n')
tot = sum(r[0] for r in rows)
print(f'"{name}" 目录: {len(rows)} 个有内容, 合计 {tot/2**30:.2f} GB, '
      f'其中含产物(整目录不可删) {mixed} 个 · 走查 {time.time()-t0:.0f}s -> {out}')
