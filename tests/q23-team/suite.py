"""复跑最新包内 Command 和同批 Swift 业务宿主，逐场景保存命令、哈希、退出码及原始日志。"""
from run import cli,lib,out,run,root,digest
import os,json,sys
tag=sys.argv[1]
assert tag.isalnum()
spec=out/('swift'+sys.argv[2]+'-swift.json')
sources=json.loads(spec.read_text())
assert all(digest(root/name)==sha for name,sha in sources.items())
failed=[]
def check(label,script,*extra):
    if not run(label+tag,[sys.executable,'-Bu','tests/'+script+'.py',cli,lib,*extra]):failed.append(label)
for name,script in [('collab','cli_desktop_collab'),('live','cli_desktop_collab_live'),
                    ('helper','cli_desktop_helpers'),('helperq','q22_helpers_queue'),
                    ('native','q23-team/native_policy'),('goals','cli_desktop_plans'),
                    ('recovery','cli_desktop_history_waiting')]:
    check(name,script)
check('frozen','cli_desktop_history','permissions','review_override','permission_guards')
for name in 'pages mail work livefork dispatch pending timing helpers policy scope outsider single flush lineage'.split():
    os.environ['CASES']=name
    check(name,'q23-team/roundtrip')
assert all(digest(root/name)==sha for name,sha in sources.items())
if failed:sys.exit(str(failed))
