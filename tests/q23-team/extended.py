"""仅对私有新布局补跑历史、目标和辅助请求原套件。"""
from run import run,out
import os,sys
tag=sys.argv[1]
assert tag.isalnum()
work=out/'.work'/tag
os.environ['Q23_TEAM_SWIFT']=str(work/'team.dylib')
failed=[]
for name,test in [('helper','cli_desktop_helpers'),('helperq','q22_helpers_queue'),('native','q23-team/native_policy'),
                  ('goals','cli_desktop_plans'),('recovery','cli_desktop_history_waiting'),('frozen','cli_desktop_history')]:
    args=['permissions','review_override','permission_guards'] if name=='frozen' else []
    if not run(name+tag,[sys.executable,'-Bu','tests/'+test+'.py',work/'team-command',work/'team-store.dylib',*args]):
        failed.append(name)
if failed:sys.exit(str(failed))
