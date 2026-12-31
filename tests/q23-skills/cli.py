from pathlib import Path
import sys,traceback,json
sys.path.insert(0,str(Path("tests").resolve()))
import cli_desktop_tools as suite
original=suite.command
def command(root,*args,**kwargs):
    body=kwargs.get("body")
    print("RUN",*args,"identity",kwargs.get("identity","local"),"revision",kwargs.get("rev"),"expected",kwargs.get("code",0),"input", (len(body),suite.digest(body)) if body else None)
    result=original(root,*args,**kwargs)
    print("REPLY",json.dumps(result,ensure_ascii=False)[:1600])
    return result
suite.command=command
failed=[]
for case in sys.argv[3:]:
    print("BEGIN",case)
    try:
        suite.exercise(getattr(suite,case))
        print("OK",case)
    except Exception:
        traceback.print_exc()
        failed.append(case)
print("FAILURES",failed)
sys.exit(bool(failed))
