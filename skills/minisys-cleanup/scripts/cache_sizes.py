# 已知缓存/垃圾位置体积清点（skill: minisys-cleanup）
# 用法: python -I cache_sizes.py
# 只读不删。数值给 AI/用户做清理决策; 删除走 MiniSys CLI 或官方命令。
import os

def du(p):
    n = 0
    for r, d, fs in os.walk(p):
        for f in fs:
            try:
                n += os.stat(os.path.join(r, f)).st_size
            except OSError:
                pass
    return n

la = os.environ['LOCALAPPDATA']
up = os.environ['USERPROFILE']
pd = os.environ.get('ProgramData', r'C:\ProgramData')

LOCS = [
    ('npm 缓存(官方clean)',      os.path.join(la, 'npm-cache')),
    ('pip 缓存(官方purge)',      os.path.join(la, 'pip', 'cache')),
    ('Yarn 缓存',               os.path.join(la, 'Yarn', 'Cache')),
    ('pnpm 存储',               os.path.join(la, 'pnpm', 'store')),
    ('pnpm-cache',              os.path.join(la, 'pnpm-cache')),
    ('NuGet 包',                os.path.join(up, '.nuget', 'packages')),
    ('Gradle 缓存',             os.path.join(up, '.gradle', 'caches')),
    ('cargo registry(谨慎)',     os.path.join(up, '.cargo', 'registry')),
    ('Maven 仓库(谨慎)',         os.path.join(up, '.m2', 'repository')),
    ('D3D 着色器缓存',           os.path.join(la, 'D3DSCache')),
    ('NVIDIA DXCache',          os.path.join(la, 'NVIDIA', 'DXCache')),
    ('NVIDIA GLCache',          os.path.join(la, 'NVIDIA', 'GLCache')),
    ('WER 错误报告',             os.path.join(la, 'Microsoft', 'Windows', 'WER')),
    ('应用崩溃转储',             os.path.join(la, 'CrashDumps')),
    ('Chrome User Data(整体!只可清各Profile的Cache子目录)', os.path.join(la, 'Google', 'Chrome', 'User Data')),
    ('Edge User Data(整体!只可清各Profile的Cache子目录)',   os.path.join(la, 'Microsoft', 'Edge', 'User Data')),
    ('VS 安装包缓存(勿删)',       os.path.join(pd, 'Microsoft', 'VisualStudio', 'Packages')),
    ('WU 下载缓存(需管理员)',     r'C:\Windows\SoftwareDistribution\Download'),
    ('回收站 C:',               r'C:\$Recycle.Bin'),
    ('用户 Temp',               os.path.join(la, 'Temp')),
    ('Windows.old',             r'C:\Windows.old'),
]

for name, p in LOCS:
    if os.path.isdir(p):
        print(f'{name:22s} {du(p)/2**20:10.1f} MB  {p}')
    else:
        print(f'{name:22s} {"—":>10}  不存在')
