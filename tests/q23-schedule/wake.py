import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path
sys.path.insert(0,str(Path('tests').resolve()))
from cli_desktop_schedules import setup,create,model,run,store,sdk,compare_receipts

with tempfile.TemporaryDirectory() as t,model() as (peer,endpoint):
    root=Path(t)/'private'
    setup(root,['clock'],endpoint)
    row=create(root,'clock','after',1,title='clock',prompt='Owned original chat')
    time.sleep(max(0,row['targetMs']/1000-time.time()+.1))
    assert run(root,'schedule-due','clock')['schedules']==[row] and not peer.calls
    for expected in (1,0):
        subprocess.run([sys.argv[3],root,str(peer.server_port),str(expected)],timeout=25,check=True)
        receipts=run(root,'schedule-history','clock')['receipts']
        receipt,=receipts
        assert receipt['state']=='completed' and receipt['id']==row['id']
        assert peer.calls==[('original','user')]
        compare_receipts(root,'clock',receipts)
        with store(root) as db:
            messages=sdk.take(sdk.lib.dc_messages(db,b'clock'))
            assert messages[-1]['content']=='OWNED_SCHEDULE_RESULT'
            source,=[m for m in messages if (m.get('source') or {}).get('kind')=='schedule']
            assert source['sequence']==receipt['sourceSequence']
            print('PASS C11 clock -> original session -> CLI persistent receipt',receipt,source['source'])
