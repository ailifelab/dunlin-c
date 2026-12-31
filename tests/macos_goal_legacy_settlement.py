"""旧动态库真实制造失败记录，新动态库读取同一临时数据库。两个进程不共享符号。"""
import ctypes as C
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading

from desktop_goal import ref
from desktop_goal_round import drive
from desktop_plan_review import ModelServer
from desktop_skill_draft_management import SDK, wire
from macos_goal_completion import SettlementPeer


def populate(sdk,root,peer):
    work=root/'work'
    work.mkdir(mode=0o700)
    db=sdk.lib.dc_open(os.fsencode(root))
    assert db
    try:
        for chat in ('old','manual','good'):
            cfg=dict(base_url='http://127.0.0.1:%s/v1'%peer.server_port,model='owned',
                     protocol='chat',stream=False,desktop_tools='ask')
            assert sdk.lib.dc_add_chat(db,chat.encode(),b'Owned',os.fsencode(work))
            g=sdk.get(db,'goal.create',chat=chat,objective='Owned '+chat,maxGoalRounds=5)
            peer.calls=0
            peer.fail=chat=='manual'
            peer.break_final=chat!='good'
            peer.probe=lambda:None
            peer.proposal=('update_goal',dict(action='complete',goal_id=g['id'],revision=g['revision']))
            result=drive(sdk,db,chat,cfg,g)
            if chat=='manual':
                sdk.get(db,'goal.complete',chat=chat,**ref(g))
            live=sdk.get(db,'goal.get',chat=chat)
            print('before',chat,result['status'],live['phase'],flush=True)
            assert result['status']==('completed' if chat=='good' else 'failed')
            assert live['phase']=='complete' and live['revision']==2,(result,peer.calls)
    finally:sdk.lib.dc_close(db)


def evidence(root):
    with sqlite3.connect((root/'conversations.sqlite').as_uri()+'?mode=ro',uri=True) as db:
        return [db.execute("select * from "+name+" order by rowid").fetchall() for name in (
            'chat_goal_changes','chat_goal_rounds','tool_records')]


def reopen(sdk,root):
    read=sdk.lib.dc_read_view
    read.argtypes,read.restype=[C.c_char_p,C.c_char_p],C.c_void_p
    original=evidence(root)
    for _ in range(2):
        db=sdk.lib.dc_open(os.fsencode(root))
        assert db
        try:
            for name in ('old','manual','good'):
                g=sdk.get(db,'goal.get',chat=name)
                snap=sdk.take(read(os.fsencode(root),wire(dict(op='goal.get',chat=name))))['data']
                assert g['phase']==snap['phase']==('paused' if name=='old' else 'complete'),g
                assert g['activation']=='disarmed' and g['revision']==2
        finally:sdk.lib.dc_close(db)
        assert original==evidence(root)
    db=sdk.lib.dc_open(os.fsencode(root))
    try:
        prior=sdk.get(db,'goal.get',chat='old')
        changed=sdk.get(db,'goal.edit',chat='old',objective='Only review',**ref(prior))
        assert changed['phase']=='paused' and changed['revision']==3
        fresh=sdk.get(db,'goal.resume',chat='old',**ref(changed))
        assert fresh['phase']=='active' and fresh['revision']==4 and fresh['activation']=='armed'
        assert sdk.get(db,'goal.rounds',chat='old')[0]['status']=='failed'
    finally:sdk.lib.dc_close(db)
    assert original[1:]==evidence(root)[1:]
    print('PASS manual and good unchanged, failed model finish paused, two restarts, explicit edit/resume, no replay')


if __name__=='__main__':
    if sys.argv[1]=='--populate':
        with ModelServer(('127.0.0.1',0),SettlementPeer) as peer:
            thread=threading.Thread(target=peer.serve_forever,daemon=True)
            thread.start()
            try:populate(SDK(sys.argv[2]),Path(sys.argv[3]),peer)
            finally:peer.shutdown();thread.join()
    else:
        with tempfile.TemporaryDirectory() as path:
            root=Path(path).resolve()
            subprocess.run([sys.executable,'-B',__file__,'--populate',sys.argv[2],str(root)],check=True,timeout=60)
            reopen(SDK(sys.argv[1]),root)
