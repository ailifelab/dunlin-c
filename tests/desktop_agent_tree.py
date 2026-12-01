"""Read persisted project job levels through the same view as native clients."""
import ctypes as C
import json
import os
from pathlib import Path
import sys
import tempfile

sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, arguments, result in (
    ('dc_open', [S], P), ('dc_close', [P], None), ('dc_free', [P], None),
    ('dc_workspace_request', [P, S], P), ('dc_read_view', [S, S], P),
    ('dc_delete_chat', [P, S], C.c_int),
):
    method = getattr(sdk, name)
    method.argtypes, method.restype = arguments, result


def call(method, owner, op, **arguments):
    raw = method(owner, json.dumps(dict(op=op, **arguments)).encode())
    assert raw, op
    try:
        return json.loads(C.string_at(raw))
    finally:
        sdk.dc_free(raw)


def accepted(result):
    assert result['ok'], result
    return result.get('data')


with tempfile.TemporaryDirectory(prefix='dunlin-agent-tree-') as tmp:
    root = Path(tmp)
    state = root/'state'
    state.mkdir(mode=0o700)
    db = sdk.dc_open(os.fsencode(state))
    assert db

    def write(op, **arguments):
        return accepted(call(sdk.dc_workspace_request, db, op, **arguments))

    def tree(project='owned', **arguments):
        return call(sdk.dc_read_view, os.fsencode(state), 'agents.tree', project=project, **arguments)

    def identifiers(page):
        return [row['id'] for row in page['rows']]

    try:
        model = dict(id='model', name='Fixture', endpoint='http://127.0.0.1:39123/v1',
                     model='owned', protocolName='chat', maxOutput=256, authentication='none')
        revision = write('config.save', revision=0, models=[model], providers=[])['revision']
        for project in ('owned', 'other'):
            work = root/project
            work.mkdir()
            write('projects.create', id=project, name=project, path=str(work), instructions='',
                  model='model', policy='ask', context=[])
        for job, parent, project in (
            ('older', '', 'owned'), ('root', '', 'owned'), ('first', 'root', 'owned'),
            ('newest', 'root', 'owned'), ('leaf', 'first', 'owned'), ('foreign', '', 'other'),
        ):
            write('agents.create', id=job, parent=parent, project=project, model='model',
                  task='Owned fixture '+job, revision=revision)

        first_root = accepted(tree(limit=1))
        assert identifiers(first_root) == ['root'] and first_root['rows'][0]['hasChildren']
        assert first_root['next'] == first_root['rows'][0]['sequence']
        remaining_roots = accepted(tree(limit=1, before=first_root['next']))
        assert identifiers(remaining_roots) == ['older'] and remaining_roots['next'] is None
        assert not remaining_roots['rows'][0]['hasChildren']
        children = accepted(tree(parent='root', limit=1))
        assert identifiers(children) == ['newest'] and children['next'] is not None
        siblings = accepted(tree(parent='root', limit=1, before=children['next']))
        assert identifiers(siblings) == ['first'] and siblings['rows'][0]['hasChildren']
        assert siblings['next'] is None
        leaf = accepted(tree(parent='first'))
        assert identifiers(leaf) == ['leaf'] and leaf['rows'][0]['parent'] == 'first'
        assert accepted(tree(parent='leaf')) == {'rows': [], 'next': None}
        assert identifiers(accepted(tree(project='other'))) == ['foreign']
        assert not tree(parent='foreign')['ok'] and not tree(project='other', parent='root')['ok']
        assert not tree(project='')['ok'] and not tree(project='missing')['ok']
        assert not tree(before=-1)['ok'] and not tree(limit=0)['ok'] and not tree(limit=101)['ok']

        sdk.dc_close(db)
        db = sdk.dc_open(os.fsencode(state))
        assert db and accepted(tree(parent='first')) == leaf
        assert sdk.dc_delete_chat(db, b'agent-root')
        adopted = accepted(tree())
        assert identifiers(adopted) == ['newest', 'first', 'older']
        assert all(not row['parent'] for row in adopted['rows'])
        assert accepted(tree(parent='first')) == leaf and not tree(parent='root')['ok']
    finally:
        sdk.dc_close(db)

print('PASS project tree levels, stable pagination, scope isolation, reopen and surviving descendants')
