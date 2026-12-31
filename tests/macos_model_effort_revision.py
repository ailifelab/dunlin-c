"""只使用临时数据库，核对添加模型和确认档位的两次独立提交及实际写入次数。"""
import sys,tempfile,sqlite3
from pathlib import Path
from desktop_skill_draft_management import SDK

assert __debug__ and sys.platform=='darwin'
sdk=SDK(sys.argv[1])
def check(folder):
    def start():
        handle=sdk.lib.dc_open(str(folder).encode())
        assert handle
        return handle
    def call(op,**payload):
        return sdk.get(db,op,**payload)
    def preview(rev,value='medium',model='new'):
        return call('chats.model.preview',chat='test',target=model,revision=rev,thinkingControl=value)
    def confirm(plan):
        return sdk.request(db,'chats.model.apply',chat=plan['chat'],target=plan['targetID'],
                revision=plan['configRevision'],currentID=plan['currentID'],pendingID=plan.get('pendingID',''),
                currentImagePolicy=plan.get('currentImagePolicy','images'),imagePolicy=plan.get('imagePolicy','images'),
                historyHash=plan['historyHash'],thinkingControl=plan['thinkingControl'])
    db=start()
    path=folder/'conversations.sqlite'
    opts=dict(endpoint='http://127.0.0.1:1/v1',protocolName='responses',authentication='none',maxOutput=16384,
              contextLimit=272000,reasoningCapabilities=['minimal','low','medium','high','xhigh','max'])
    previous=[dict(opts,id='m%d'%i,name='Model %d'%i,model='m%d'%i,reasoningEffort='medium') for i in range(9)]
    target=dict(opts,id='new',name='New',model='new')
    try:
        # 全程使用共享接口建档，避免直接修改版本号造成假阳性。
        for revision in range(93):
            previous[0]['name']='Model zero %d'%revision
            registered=call('config.save',revision=revision,models=previous,providers=[])
            assert registered['revision']==revision+1
        assert sdk.lib.dc_add_chat(db,b'test',b'test',b'')
        call('chats.update',id='test',field='model',value='m0')
        sdk.lib.dc_close(db)
        db=None
        with sqlite3.connect(path) as sql:
            sql.execute("CREATE TABLE writes(rev INTEGER, kind TEXT)")
            for kind in ('UPDATE','INSERT','DELETE'):
                rec='OLD' if kind=='DELETE' else 'NEW'
                sql.execute("CREATE TRIGGER count_"+kind+" AFTER "+kind+" ON configuration_registry BEGIN INSERT INTO writes VALUES("+rec+".revision,'"+kind+"'); END")
        sql.close()
        db=start()
        assert call('config.list')==registered
        added=call('config.save',revision=93,models=previous+[target],providers=[])
        assert added['revision']==94 and added['models']==previous+[target]
        assert 'reasoningEffort' not in added['models'][-1]
        print('PASS 93 to 94, added tenth model, six supported levels and no selected level')
        cancelled=preview(94,'low')
        assert cancelled['thinkingControl']=='low' and call('config.list')==added
        plan=preview(94)
        assert call('config.list')==added
        applied=confirm(plan)
        assert applied['ok'],applied
        committed=call('config.list')
        assert committed==applied['data']['configuration']==dict(added,revision=95,models=previous+[dict(target,reasoningEffort='medium')])
        assert not confirm(cancelled)['ok'] and not confirm(plan)['ok']
        print('PASS 94 to 95, only selected effort changed, cancelled preview and stale confirmations did not commit')
        for model in ('m0','new','m0','new'):
            same=confirm(preview(95,model=model))
            assert same['ok'] and 'configuration' not in same['data'] and call('config.list')==committed
        sdk.lib.dc_close(db)
        db=None
        db=start()
        assert call('config.list')==committed and call('chats.metadata',id='test')['model']=='new'
    finally:
        if db:sdk.lib.dc_close(db)
    with sqlite3.connect(path) as sql:
        writes=sql.execute("select rev,kind from writes order by rowid").fetchall()
        assert writes==[(94,'UPDATE'),(95,'UPDATE')],writes
        assert sql.execute('select count(*) from run_records').fetchone()==(0,)
    sql.close()
    print('PASS SQLite writes',writes,'repeat same level x4, reopen and preview wrote nothing, no inference')

with tempfile.TemporaryDirectory() as folder:
    check(Path(folder).resolve())
