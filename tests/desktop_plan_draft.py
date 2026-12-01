"""Private plan drafts and immutable owner review through the Desktop SDK."""
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

from desktop_skill_draft_management import SDK, wire

P, S = C.c_void_p, C.c_char_p


def exercise(sdk, root):
    data, work = root/'data', root/'work'
    data.mkdir(mode=0o700)
    work.mkdir(mode=0o700)
    lib = sdk.lib
    lib.dc_read_view.argtypes, lib.dc_read_view.restype = [S,S],P
    db = lib.dc_open(os.fsencode(data))
    assert db

    def request(op, chat='plan', **fields):
        return sdk.request(db,op,chat=chat,**fields)

    def accepted(op, **fields):
        response = request(op,**fields)
        assert response['ok'], (op,response)
        return response['data']

    def rejected(op, reason, **fields):
        assert request(op,**fields)==dict(ok=False,error=reason),(op,fields)

    def submit(version):
        return accepted('plan.draft.submit',draftRevision=version)

    def decide(row, choice, **fields):
        return request('plan.draft.decide',review=row['id'],draftRevision=row['draftRevision'],
                       sha256=row['sha256'],decision=choice,**fields)

    try:
        for name in ['plan','other']:
            assert lib.dc_add_chat(db,name.encode(),name.encode(),os.fsencode(work))
        empty = accepted('plan.draft.get')
        assert empty==dict(draftRevision=0,plan='')
        initial = accepted('plan.draft.save',draftRevision=0,plan='# 草稿\nChoose an approach.')
        assert initial['draftRevision']==1
        rejected('plan.draft.submit','plan_draft_review_unavailable',draftRevision=1)
        rejected('plan.draft.save','plan_draft_changed',draftRevision=0,plan='# Stale')
        rejected('plan.draft.save','invalid_json',draftRevision=1,plan='a\0b')
        rejected('plan.draft.save','invalid_plan_draft',draftRevision=1,plan='a'*16385)
        accepted('plan.set',revision=0,enabled=True)
        first = submit(1)
        assert first['state']=='submitted' and first['plan']==initial['plan']
        assert first['sha256']==hashlib.sha256(first['plan'].encode()).hexdigest()
        rejected('plan.draft.submit','plan_draft_already_reviewed',draftRevision=1)
        assert decide(first,'approved',chat='other')['error']=='plan_review_changed'
        reviewed = decide(first,'returned',feedback='Use a smaller fixture. 中文')
        assert reviewed['ok'] and reviewed['data']['state']=='returned'
        assert reviewed['data']['feedback']=='Use a smaller fixture. 中文'
        assert not decide(first,'approved')['ok']
        changed = accepted('plan.draft.save',draftRevision=1,plan='# Revision\nUse a smaller fixture.')
        second = submit(changed['draftRevision'])
        assert not request('plan.draft.decide',review=second['id'],draftRevision=2,
                           sha256='0'*64,decision='approved')['ok']
        rejected('plan.draft.decide','invalid_plan_draft_decision',review=second['id'],draftRevision=2,
                 sha256=second['sha256'],decision='approved',feedback='Only on return')
        accepted('plan.draft.save',draftRevision=2,plan='# Newest\nUse the approved boundaries.')
        assert not decide(second,'approved')['ok']
        third = submit(3)
        accepted('plan.set',revision=1,enabled=False)
        assert decide(third,'approved')['error']=='plan_review_changed'
        accepted('plan.set',revision=2,enabled=True)
        accepted('plan.draft.save',draftRevision=3,plan='# Final\nRead the owned report.')
        fourth = submit(4)
        lib.dc_close(db)
        db=lib.dc_open(os.fsencode(data))
        assert db
        read=sdk.take(lib.dc_read_view(os.fsencode(data),wire(dict(op='plan.draft.get',chat='plan'))))
        assert read['data']['pendingReview']==fourth
        read_only=sdk.take(lib.dc_read_view(os.fsencode(data),wire(dict(op='plan.draft.save',chat='plan'))))
        assert not read_only['ok']
        result=decide(fourth,'approved')
        assert result['ok'] and result['data']['state']=='approved',result
        assert accepted('plan.status')==dict(active=False,wanted=False,revision=4)
        history=accepted('plan.reviews')['items']
        assert [row['state'] for row in history]==['approved','superseded','superseded','returned'],history
        assert [row['draftRevision'] for row in history]==[4,3,2,1]
        assert accepted('grants.list')==[]
        assert accepted('plan.draft.get',chat='other')==empty
        lib.dc_chat_fork.argtypes,lib.dc_chat_fork.restype=[P,S,S,S,C.c_int64,C.c_int,P,P],P
        lib.json_object_to_json_string_ext.argtypes,lib.json_object_to_json_string_ext.restype=[P,C.c_int],S
        lib.json_object_put.argtypes,lib.json_object_put.restype=[P],C.c_int
        fork=lib.dc_chat_fork(db,b'plan',b'fork',None,-2,0,None,None)
        assert fork
        try:
            assert json.loads(lib.json_object_to_json_string_ext(fork,0))['ok']
        finally:
            lib.json_object_put(fork)
        assert accepted('plan.draft.get',chat='fork')==empty
        assert accepted('plan.reviews',chat='fork')['items']==[]
        assert lib.dc_delete_chat(db,b'plan')
        assert lib.dc_add_chat(db,b'plan',b'new',os.fsencode(work))
        assert accepted('plan.draft.get')==empty and accepted('plan.reviews')['items']==[]
        accepted('plan.draft.save',draftRevision=0,plan='Incomplete text can be saved')
        accepted('plan.set',revision=0,enabled=True)
        rejected('plan.draft.submit','invalid_plan_draft_heading',draftRevision=1)
        print('PASS durable draft CAS, exact independent review, bounded feedback, stale/duplicate handling, reopen, no tool grant, isolation and cleanup')
    finally:
        lib.dc_close(db)


if __name__=='__main__':
    with tempfile.TemporaryDirectory(prefix='dunlin-plan-draft-') as temp:
        exercise(SDK(sys.argv[1]),Path(temp))
