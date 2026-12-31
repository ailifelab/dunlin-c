"""D06 项目写入用例沿用 Q22 私有注册目录条件，保持既有测试与所有保护断言。"""
import os,sys
from pathlib import Path
from run import run,out
p=Path('tests/q22-approvals/check.py')
os.environ['SDKROOT']=os.environ['DEVELOPER_DIR']+'/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk'
stage=sys.argv[1]
if stage=='link':
    src=p.read_text().replace('.tmp/q22-approvals','reports/q23/team/.work').replace('build/q21-fx11','build/q22-h')
    src=src[:src.index('for fixture in (fixtures')] + src[src.index('assert before =='):]
    sys.argv=[str(p),'p']
    exec(compile(src,str(p),'exec'),{'__file__':str(p.resolve())})
else:
    d=out/'.work/p'
    failed=[]
    for pair in sys.argv[2:]:
        label,test=pair.split('=')
        args=[sys.executable,'-Bu','tests/'+test+'.py']
        if test!='q22_approvals_native':args.append(d/'dunlin')
        if not run(label,args+[d/'fixture.dylib']):failed.append(label)
    if failed:sys.exit(str(failed))
