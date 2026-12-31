"""用私有库的合成引用验证登记删除，不启动 SSH 或写授权。"""
import sys, tempfile, os, hashlib
from contextlib import closing
from pathlib import Path
assert sys.platform=='darwin' and __debug__
repo=Path(__file__).resolve().parents[3]
sys.path.insert(0,str(repo/'tests'))
lib=repo/'build/q23-a/libdunlin-test.dylib'
print(lib,hashlib.sha256(lib.read_bytes()).hexdigest())
sys.argv=[__file__,str(repo/'unused'),str(lib)]
from cli_desktop_remote_settings import owner,workspace,sdk,encode
from cli_desktop_controls import take
from desktop_fixture_sqlite import connect
os.umask(0o077)
with tempfile.TemporaryDirectory(dir=repo/'reports/q23/settings/.work') as tmp:
    root=Path(tmp)
    with owner(root) as (_,db):
        assert sdk.dc_bind_identity(db,b'local')
        assert sdk.dc_add_chat(db,b'fixture',b'fixture',b'')
        def delete(name,rev):
            return take(sdk.dc_workspace_request(db,encode(dict(op='remote_hosts.remove',name=name,expectedRevision=rev))))
        with closing(connect(root/'conversations.sqlite')) as sql:
            for state in ('returned','admitted'):
                host=dict(name=state,host='127.0.0.1',port=2222,user='fixture',identity='/nonexistent/key',known_hosts='/nonexistent/known')
                row=workspace(db,'remote_hosts.save',host=host,expectedRevision=0)
                rev=row['revision']
                sql.execute("""INSERT INTO ssh_broker_audit
                  (id,chat,target,host,port,user,identity,known_hosts,target_revision,command_summary,command_sha256,grant_id,state,ssh_spawned)
                  SELECT ?,'fixture',name,host,port,user,identity,known_hosts,revision,'synthetic',?,0,?,0 FROM remote_hosts WHERE name=?""",
                    (state,'0'*64,state,state))
                sql.commit()
                assert sql.execute("SELECT count(*) FROM ssh_broker_audit a JOIN remote_hosts h ON a.target=h.name AND a.target_revision=h.revision WHERE a.id=?",(state,)).fetchone()==(1,)
                assert not delete(state,rev+1)['ok']
                assert workspace(db,'remote_hosts.list')==[row]
                result=delete(state,rev)
                print(state,'stale rejected, matching revision',rev,'remove',result)
                assert result['ok'] and workspace(db,'remote_hosts.list')==[]
                assert sql.execute("SELECT state,target_revision,ssh_spawned FROM ssh_broker_audit WHERE id=?",(state,)).fetchone()==(state,rev,0)
                print('snapshot retained, ssh_spawned=0')
            tables=sql.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall()
            refs=[tbl for (tbl,) in tables if any(f[2]=='remote_hosts' for f in sql.execute('PRAGMA foreign_key_list("'+tbl.replace('"','""')+'")').fetchall())]
            print('tables referencing remote_hosts by foreign key',refs)
            assert not refs
    with owner(root) as (_,db):
        assert workspace(db,'remote_hosts.list')==[]
        print('PASS reopened empty, no SSH. No independent deletion guard observed for either synthetic audit state.')
