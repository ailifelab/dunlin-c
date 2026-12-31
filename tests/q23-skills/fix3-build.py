"""复用已核验的本机链接参数，只向私有临时目录写入。"""
import hashlib,json,os,subprocess
from pathlib import Path
tmp=Path(os.environ['TMPDIR'])
assert tmp==Path.home() and tmp.name.startswith('q23-skills.')
meta=Path('build/q23-c/inputs.json')
info=json.loads(meta.read_text())
args=info['command']
assert args[-2]=='-o' and args[0]=='cc' and args.count('desktop/mcp_tools.c')==1
args[-1]=str(tmp/'private.dylib')
args.remove('-g')
args[args.index('-O2')]='-O0'
files={Path(item['path']) for item in info['inputs']}|{Path(v) for v in args if v.endswith(('.a','.o','.c'))}|{meta}
def snapshot():
    return {str(p):hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(files)}
before=snapshot()
print(json.dumps({'inputs':before,'command':args},indent=1),flush=True)
subprocess.run(args,check=True)
after=snapshot()
assert before==after,[p for p in before if before[p]!=after[p]]
