"""直接运行 WorkspaceStore 使用的工作连接入口，仅合成固定动作，人工回调只拒绝。"""
from pathlib import Path
import os,sys,tempfile,ctypes as C
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import cli_desktop_history as h
lib=h.sdk
P,S,I=C.c_void_p,C.c_char_p,C.c_int
def api(name,ret,*args):
    func=getattr(lib,'dc_'+name)
    func.argtypes=args
    func.restype=ret
    return func

open_worker=api('open_chat_worker',P,P,S)
control=api('live_permissions_open_for_chat',P,S,S)
close=api('live_permissions_close',None,P)
goal_run=api('chat_worker_continue_goal_with_live_permissions',P,P,S,S,S,C.c_int64,P,S,P,P)
message=api('run_message_with_live_permissions',P,P,S,S,S,P,S,S,P,P,S,P,P)
retry=api('retry_chat_turn_with_vault',P,P,S,S,S,P,S,P)
handoff=api('chat_worker_handoff_goal',I,P,P)
approval=C.CFUNCTYPE(I,P,S,S)
class Hooks(C.Structure):
    _fields_=[('user',P),('event',P),('approve',approval),('cancelled',P)]

def exercise(f,entry,mode):
    chat='owned'
    with h.loopback(f,chat) as server:
        with f.writer(): f.request('permissions.set',chat=chat,mode=mode)
        if entry in ('retry','resume'):
            prior=h.failed_turn(f,server,chat,'interrupt' if entry=='resume' else 'failure','ask')
            frozen=h.frozen_record(f,chat,prior)
        with f.writer():
            config=f.request('config.model',id='m',revision=1)
            config.update(desktop_tools='ask',stream=entry=='resume')
            if entry=='goal':
                goal=f.request('goal.create',chat=chat,objective='owned',maxGoalRounds=2)
            seen=[]
            @approval
            def deny(_,tool,args):
                seen.append(tool)
                return 0
            hooks=Hooks(None,None,deny,None)
            worker=open_worker(f.db,chat.encode())
            # 与前台相同，仅新输入和可见目标持有实时权限控制。恢复沿用冻结输入。
            gate=control(os.fsencode(f.root),chat.encode()) if entry in ('ordinary','goal') else None
            assert worker and (gate or entry in ('retry','resume'))
            server.mode='write'
            count=len(server.requests)
            args=(worker,chat.encode(),h.enc(config))
            try:
                if entry=='goal':
                    raw=goal_run(*args,goal['id'].encode(),goal['revision'],C.byref(hooks),b'',None,gate)
                elif entry=='retry':
                    raw=retry(*args,prior.encode(),C.byref(hooks),b'',None)
                else:
                    committed=I()
                    raw=message(*args,None if entry=='resume' else b'proposal',C.byref(hooks),b'',None,C.byref(committed),None,None,None,gate)
                result=h.unpack(raw)
                print(entry,mode,result.get('status'),result.get('error'),seen,len(server.requests)-count,flush=True)
                assert handoff(f.db,worker)
            finally:
                if gate:close(gate)
                lib.dc_close(worker)
        saved=mode=='agent'
        assert result['status']==('completed' if saved else 'denied')
        assert seen==([] if saved else [b'write_file'])
        item=f.work/'must-not-exist.txt'
        assert item.read_bytes()==b'private-argument' if saved else not item.exists()
        records=f.call('receipt-list',chat)['items']
        assert len(records)==int(saved)
        row,=f.call('history-tools',chat)['items']
        detail=f.call('history-tool',chat,row['id'])
        assert detail['grantAllowed']==saved and detail['grantStatus']==('expired' if saved else 'denied')
        if entry in ('retry','resume'):assert h.frozen_record(f,chat,prior)==frozen
        print('PASS native',entry,mode,'fresh CLI readback grant',detail['grantStatus'],'receipts',len(records))
errors=[]
for entry in ['ordinary','goal','retry','resume']:
    for mode in ['request','agent']:
        with tempfile.TemporaryDirectory() as root:
            try:exercise(h.Fixture(Path(root)),entry,mode)
            except Exception:
                import traceback
                traceback.print_exc()
                errors.append([entry,mode])
assert not errors, errors
