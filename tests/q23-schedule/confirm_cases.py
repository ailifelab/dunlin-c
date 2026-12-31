import sys
from pathlib import Path
import threading
import subprocess
import json
import tempfile
sys.path.insert(0,str(Path('tests').resolve()))
from cli_desktop_schedules import setup,run,store,sdk,wire
from desktop_goal_round import RoundPeer,ModelServer

with tempfile.TemporaryDirectory() as temp,ModelServer(('127.0.0.1',0),RoundPeer) as peer:
    peer.calls,peer.fail,peer.proposal=0,False,None
    thread=threading.Thread(target=peer.serve_forever,daemon=True)
    thread.start()
    try:
        root=Path(temp)/'goal'
        setup(root,['g'])
        run(root,'--stdin','goal-create','g',2,body=b'Initial')
        def current():
            with store(root) as db:
                return sdk.get(db,'goal.get',chat='g')
        def confirm(row,expected=False,**fields):
            payload=dict(row=row,port=peer.server_port,**fields)
            result=json.loads(subprocess.check_output([sys.argv[3],root,'g','goal','confirm'],input=wire(payload),timeout=20))
            if expected:
                assert result['status']=='completed' and peer.calls==1
            else:
                assert result['error']=='not_scheduled' and not peer.calls
            print('confirm',fields,result)
        a=current()
        confirm(a,draft='hold')
        confirm(a,changed=True)
        run(root,'--revision',1,'goal-limit','g',a['id'],3)
        confirm(a)
        b=current()
        run(root,'--stdin','--revision',2,'goal-block','g',b['id'],body=b'Wait')
        confirm(b)
        assert not run(root,'goal-history','g')['rounds']
        confirm(current(),True)
        hist=run(root,'goal-history','g')['rounds']
        assert len(hist)==1 and hist[0]['round']==1 and hist[0]['status']=='completed'
        print('PASS C08 Swift canRun + confirm -> plan and goal reread -> changeGoal -> worker -> CLI',hist)
    finally:
        peer.shutdown()
        thread.join()
