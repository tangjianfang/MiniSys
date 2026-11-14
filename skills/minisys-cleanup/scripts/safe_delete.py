# 受控直接删除（skill: minisys-cleanup）—— 缓存外路径的唯一删除通道
# 用法: python -I safe_delete.py --audit <audit.tsv> --request <req.txt> [--dry-run]
#
# 背景（2026-11-14 审计 R3）: 构建树等路径不在 MiniSys CLI 的扫描缓存里,
# 历史上用裸 python rmtree 删除——无复验、无审计、无产物保护, npm debug
# 包误删事故就发生在这条通道。本脚本把它变成受控通道:
#   1. 请求里的每个路径**必须**来自指定 audit TSV（来源绑定, 防幻觉路径）
#   2. 删除前逐项复验磁盘状态: 不存在→跳过; 目录内含产物(exe/dll/lib...)
#      →拒绝; node_modules/[SYS] 路径→拒绝
#   3. 只读属性自动清除; 进程锁定(win32=5)记 FAILED 不硬杀
#   4. 每项裁决写 %LOCALAPPDATA%\MiniSys\ai\manual-deletes.jsonl（审计日志）
# 默认 --dry-run; 真删需显式 --execute。
import argparse, json, os, shutil, stat, time

ap = argparse.ArgumentParser()
ap.add_argument('--audit', required=True, help='audit TSV（路径必须出自其中）')
ap.add_argument('--request', required=True, help='删除请求 txt（一行一路径）')
ap.add_argument('--execute', action='store_true', help='真删（默认 dry-run）')
args = ap.parse_args()

PRODUCT_EXTS = {'.exe', '.dll', '.lib', '.a', '.so', '.dylib', '.pyd',
                '.msi', '.appx', '.apk'}
DENY_MARKERS = ('\\node_modules\\', '\\.pnpm\\', '\\yarn\\cache\\',
                '\\npm-cache\\_npx\\')
PROTECTED = ('c:\\windows\\', 'c:\\program files\\', 'c:\\program files (x86)\\',
             'c:\\programdata\\')

# 1) 来源绑定: 读 audit TSV 的全部路径列（最后一列或第 7 列）
allowed = set()
for line in open(args.audit, encoding='utf-8'):
    parts = line.rstrip('\n').split('\t')
    if len(parts) >= 5 and parts[-1]:
        allowed.add(parts[-1].rstrip('\\').lower())
if not allowed:
    raise SystemExit('audit TSV 无路径行')

# 2) 请求路径
reqs = []
for line in open(args.request, encoding='utf-8-sig'):
    p = line.strip().strip('"')
    if p and not p.startswith('#'):
        reqs.append(p)

def dir_has_product(p):
    for r, d, fs in os.walk(p):
        for f in fs:
            if os.path.splitext(f)[1].lower() in PRODUCT_EXTS:
                return f
    return None

log_path = os.path.join(os.environ['LOCALAPPDATA'], 'MiniSys', 'ai',
                        'manual-deletes.jsonl')
os.makedirs(os.path.dirname(log_path), exist_ok=True)
freed, verdicts = 0, []
for p in reqs:
    v = {'path': p, 'time': time.strftime('%Y-%m-%d %H:%M:%S'),
         'dryRun': not args.execute}
    low = p.rstrip('\\').lower()
    if low not in allowed:
        v['status'] = 'REJECTED_NOT_IN_AUDIT'
        v['reason'] = '路径不在指定的 audit 清单里（来源绑定失败）'
    elif low.startswith(PROTECTED):
        v['status'] = 'REJECTED_PROTECTED'
        v['reason'] = '系统保护区'
    elif any(m in (low + '\\') for m in DENY_MARKERS):
        v['status'] = 'REJECTED_NPM_PATH'
        v['reason'] = 'npm 依赖/缓存路径'
    elif not os.path.exists(p):
        v['status'] = 'SKIPPED_MISSING'
        v['reason'] = '已不存在'
    elif os.path.isdir(p):
        prod = dir_has_product(p)
        if prod:
            v['status'] = 'REJECTED_HAS_PRODUCT'
            v['reason'] = f'目录含产物文件 {prod}，整目录拒绝删除'
        else:
            size = sum(st.st_size for r, d, fs in os.walk(p)
                       for st in [os.stat(os.path.join(r, f))]
                       if not os.path.islink(os.path.join(r, f)))
            if args.execute:
                def onerr(func, path, exc):
                    try:
                        os.chmod(path, stat.S_IWRITE)
                        func(path)
                    except OSError:
                        pass
                shutil.rmtree(p, onerror=onerr, ignore_errors=True)
                if os.path.isdir(p):
                    v['status'] = 'FAILED'
                    v['reason'] = '删除后仍存在（锁定？）'
                else:
                    v['status'] = 'DELETED'
                    freed += size
            else:
                v['status'] = 'PENDING_DELETE'
                freed += size
    else:
        if os.path.splitext(p)[1].lower() in PRODUCT_EXTS:
            v['status'] = 'REJECTED_PRODUCT_FILE'
            v['reason'] = '产物文件（exe/dll/lib...）不通过本通道删除'
        elif args.execute:
            try:
                os.chmod(p, stat.S_IWRITE)
                os.remove(p)
                v['status'] = 'DELETED'
            except OSError as e:
                v['status'] = 'FAILED'
                v['reason'] = f'win32={e.winerror} {e.strerror}'
        else:
            v['status'] = 'PENDING_DELETE'
    verdicts.append(v)

with open(log_path, 'a', encoding='utf-8') as f:
    for v in verdicts:
        f.write(json.dumps(v, ensure_ascii=False) + '\n')

n = {}
for v in verdicts:
    n[v['status']] = n.get(v['status'], 0) + 1
summary = ', '.join(f'{k}={v}' for k, v in sorted(n.items()))
print(('已删除' if args.execute else '[dry-run] 将删除') +
      f'：共 {len(reqs)} 项，涉及 {freed/2**20:.1f} MB')
print(summary)
print(f'逐项裁决已记录 -> {log_path}')
if any(v['status'].startswith('REJECTED') for v in verdicts):
    print('存在拒绝项——见上方明细；不要绕过，改用正确通道（build_tree_audit 区分产物）')
