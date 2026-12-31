"""在私有库写入后，用两个独立 CLI 进程核验摘要与修订。"""
from pathlib import Path
import sys,subprocess,json,copy
sys.path.insert(0,str(Path('tests').resolve()))
import cli_desktop_tools as t
private,_,host,bundle=sys.argv[1:]
def check(folder):
    root=t.base_case(folder)
    peer=folder/'peer'
    peer.write_text('#!/bin/sh\ntouch "$PWD/trace"\n')
    peer.chmod(0o700)
    t.confirm(root,'mcp-add','other','stdio',peer,folder,'--first','--second',rev=1)
    t.confirm(root,'mcp-add','custom','http','https://example.invalid/custom','none',rev=2)
    def cold():
        with t.owner(root) as (db,_):
            data=t.request(db,'mcp.list')
        try:
            replies=[]
            for t.cli in (private,bundle):
                replies.append(t.command(root,'mcp-show','other'))
        finally:
            t.cli=private
        assert replies[0]==replies[1] and replies[0]['revision']==data['revision']
        key=replies[0]['server']['configurationHash']
        print('COLD private=bundle',key,data)
        return data,key
    def save(data,error=None):
        print('SAVE',data,'expected',error)
        with t.owner(root) as (db,_):
            out=t.take(t.sdk.dc_workspace_request(db,t.encode(dict(data,op='mcp.save'))))
        if error:
            assert not out['ok'] and out['error']==error,out
        else:
            assert out['ok'] and out['data']['servers']==data['servers'] and out['data']['revision']==data['revision']+1,out
    start,old=cold()
    subprocess.run([host,str(root),'allowOnly','15000','16384','1048576','2097152','131072'],cwd=folder,check=True)
    updated,key=cold()
    assert old==key and updated['revision']==4
    assert t.encode(start['servers'][0])==t.encode(updated['servers'][0])
    t.confirm(root,'mcp-enable','other',old,rev=4)
    assert not (folder/'trace').exists()
    print('PASS unchanged stdio old hash accepted at revision 4 without launch')
    t.confirm(root,'mcp-disable','other',rev=5)
    data,_=cold()
    other=next(row for row in data['servers'] if row['serverName']=='other')
    other['env']['LANG']='C'
    other['allowedTools']=['one','two']
    save(data)
    baseline,key=cold()
    save(data,'mcp_configuration_changed')
    for patch in [dict(enabled=0),dict(args=[False]),dict(env={'INVALID':'x'}),dict(unknown=1)]:
        bad=copy.deepcopy(baseline)
        next(row for row in bad['servers'] if row['serverName']=='other').update(patch)
        save(bad,'invalid_mcp_configuration')
    assert cold()==(baseline,key)
    print('PASS stale revision and invalid types/fields rejected without writes')
    reordered=copy.deepcopy(baseline)
    reordered['servers'].reverse()
    for row in reordered['servers']:
        if 'env' in row:row['env']=dict(reversed(row['env'].items()))
    reordered['servers']=[dict(reversed(row.items())) for row in reordered['servers']]
    save(reordered)
    data,new=cold()
    assert new==key and t.encode(data['servers'])==t.encode(baseline['servers'][::-1])
    print('PASS server order changed, nested and top-level representations retained by name')
    for patch in [dict(args=['--second','--first']),dict(allowedTools=['two','one']),dict(env={'LANG':'POSIX','ELECTRON_RUN_AS_NODE':'1'}),dict(toolResultBytes=16384),dict(toolResultBytes=17001)]:
        next(row for row in data['servers'] if row['serverName']=='other').update(patch)
        save(data)
        data,new=cold()
        assert new!=key
        t.command(root,'mcp-enable','other',key,rev=data['revision'],code=64)
        assert cold()==(data,new) and not (folder/'trace').exists()
        print('PASS effective change rejects old hash 64',patch)
        key=new
    t.confirm(root,'mcp-enable','other',key,rev=data['revision'])
    assert not (folder/'trace').exists()
    print('PASS fresh authorization accepted without launch')
t.exercise(check)
