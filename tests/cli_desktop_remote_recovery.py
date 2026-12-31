"""仅构造合成的未完回合标记。查询前后不重开桌面写者，排除测试程序触发启动恢复。"""
from pathlib import Path
from contextlib import closing
import os,sys,tempfile
sys.path.insert(0,str(Path(__file__).resolve().parent))
from cli_desktop_remote_settings import owner,run,review,save_args,LIST,connect,sdk,catalog_request
with tempfile.TemporaryDirectory(prefix='synthetic-remote-') as folder:
    base=Path(folder).resolve()
    root=base/'identity'
    root.mkdir(mode=0o700)
    for key in ("HOME","CFFIXED_USER_HOME","TMPDIR","XDG_DATA_HOME","XDG_CONFIG_HOME","XDG_CACHE_HOME","XDG_STATE_HOME"):
        os.environ[key]=str(base)
    with owner(root) as (catalog,store):
        catalog_request(catalog, "create", id="other", name="第二个身份", kind="person", members=[])
        assert sdk.dc_bind_identity(store,b'local')
        assert sdk.dc_add_chat(store,b'test-chat',b'local fixture',bytes(base))
        dbpath=root/"conversations.sqlite"
        with closing(connect(dbpath)) as db:
            run_id='1'*64
            db.execute("INSERT INTO run_records(id,chat,profile,snapshot) VALUES (?,'test-chat','fixture','{}')",(run_id,))
            db.execute("INSERT INTO desktop_model_requests VALUES (?,'test-chat',1,0,1,0)",(run_id,))
            db.commit()
    target=dict(name="fixture",host="fixture.invalid",port=22,user="fixture",identity=str(base/"absent/private-reference"),known_hosts=str(base/"absent/private-known"))
    def pending():
        with closing(connect(dbpath.as_uri()+"?immutable=1",uri=True)) as db:
            return db.execute("SELECT interrupted FROM desktop_model_requests WHERE run=?",(run_id,)).fetchone()
    print('before',pending())
    assert pending()==(0,)
    run(root,LIST)
    print('after list',pending())
    assert pending()==(0,)
    review(root,*save_args(target),proposal=target,code=1,answer=b'\n')
    print('after cancel',pending())
    assert pending()==(0,)
    print('after confirmed save',review(root,*save_args(target),proposal=target),pending())
    assert pending()==(0,),"a settings write also marked an unrelated synthetic request interrupted"
    print("PASS remote host registration left pending model request intact")
