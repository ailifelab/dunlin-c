"""复用原恢复测试，仅执行额度相关场景，保留原始双请求及期限断言。"""
from pathlib import Path
import hashlib,os,sys,tempfile
r=Path('reports/q23/quota/mac2').resolve()
assert all((r.parent.parent/'lead'/n).exists() for n in ('mac2.ready','sdk3.ready'))
sys.path.insert(0,str(Path('tests').resolve()))
source=Path('tests/macos_chat_restart.py')
lib=Path('build/q23-c/libdunlin-test.dylib').resolve()
binary=r/'mac2host'
for p in (source,lib,binary,Path('tests/macos_chat_restart.swift')):
 print(hashlib.sha256(p.read_bytes()).hexdigest(),p)
s=source.read_text()
start=s.index('for first, second in [')
s=s[:start]+'''for first,second in [('pauseWait','refreshOK'),('pauseWait','refreshFail'),('depleted','restored'),('pauseWait','refill'),('quota','refill'),('quota','switch')]:
'''+s[s.index('    with tempfile.TemporaryDirectory()',start):]
sys.argv=[str(source),str(lib),str(binary)]
with tempfile.TemporaryDirectory(dir=r) as home:
 os.environ.clear()
 os.environ.update(HOME=home,CFFIXED_USER_HOME=home,TMPDIR=home,XDG_CONFIG_HOME=home,PATH='/usr/bin:/bin')
 tempfile.tempdir=home
 exec(compile(s,str(source),'exec'))
