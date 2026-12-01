"""Review a portable Skill in two independent Desktop identities."""
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

from desktop_skill_draft_management import SDK
from desktop_skill_draft_proposal import Server
from desktop_skill_draft_suggestion import Peer, add_chat, run, source


def check(sdk, sender, recipient, work, peer):
    chat = 'private-source-chat'
    add_chat(sdk, sender, work, chat)
    add_chat(sdk, recipient, work, 'receiving-chat')
    assert run(sdk, sender, peer, chat, 'text-only') == 'completed'
    draft = sdk.get(sender, 'skills.drafts.create', **source(sdk, sender, chat))
    private = dict(title='PRIVATE_TITLE', applicability='PRIVATE_PREFERENCE',
                   steps=['PRIVATE_STEP'], checks=['PRIVATE_CHECK'], redactions=['PRIVATE_NOTE'])
    public = dict(title='Shared procedure', applicability='For a repeatable test',
                  steps=['Check the public result'], checks=['Compare the public result'])
    review = dict(id=draft['id'], revision=draft['revision'], content=public)

    def deny(db, op, error, **fields):
        result = sdk.request(db, op, **fields)
        assert result.get('error') == error and not result['ok'], (op, result)

    def registry(db, scope='global', scope_id=''):
        return sdk.get(db, 'skills.list', scope=scope, scopeID=scope_id)

    preview = 'skills.drafts.sharePreview'
    export = 'skills.drafts.shareExport'
    received_preview = 'skills.shared.preview'
    received_import = 'skills.shared.import'
    deny(sender, preview, 'skill_draft_changed', **review)
    updated = sdk.get(sender, 'skills.drafts.update', **{key: review[key] for key in ('id', 'revision')}, **private)
    review['revision'] = updated['revision']
    approved = sdk.get(sender, 'skills.drafts.approve', id=draft['id'], revision=updated['revision'])
    sdk.get(sender, 'skills.bind', scope='chat', scopeID=chat, mode='enable',
            **{key: approved[key] for key in ('source', 'package', 'version')})
    count = len(peer.requests)
    deny(recipient, preview, 'skill_draft_changed', **review)
    deny(sender, preview, 'skill_draft_changed', **dict(review, revision=1))
    deny(sender, preview, 'invalid_shared_skill', **dict(review, content=private))
    deny(sender, preview, 'invalid_json', **dict(review, content=dict(public, steps=['bad\0text'])))

    reviewed = sdk.get(sender, preview, **review)
    package = reviewed['package']
    assert package['content'] == public
    assert set(package) == {'format', 'content', 'digest'}
    assert reviewed['reviewDigest'] != package['digest']
    deny(sender, export, 'skill_share_review_changed', **review)
    deny(sender, export, 'skill_share_review_changed', **dict(
        review, content=dict(public, steps=['Changed after preview']), reviewDigest=reviewed['reviewDigest']))
    sdk.get(sender, 'chats.update', id=chat, field='archived', value=True)
    deny(sender, export, 'skill_draft_source_unavailable', **review, reviewDigest=reviewed['reviewDigest'])
    sdk.get(sender, 'chats.update', id=chat, field='archived', value=False)
    assert sdk.get(sender, export, **review, reviewDigest=reviewed['reviewDigest']) == package
    serialized = json.dumps(package)
    for secret in (draft['id'], chat, approved['digest'], 'PRIVATE_', 'OWNED_FINAL_REPLY'):
        assert secret not in serialized
    assert len(registry(sender)) == 1 and registry(sender, 'chat', chat)[0]['enabled']
    assert not registry(recipient)

    for malformed in (dict(package, format='unsupported'), dict(package, bindings=[]),
                      dict(package, content=dict(public, source=chat))):
        deny(recipient, received_preview, 'invalid_shared_skill', package=malformed)
    tampered = dict(package, content=dict(public, steps=['Changed in transit']))
    deny(recipient, received_preview, 'shared_skill_digest_mismatch', package=tampered)
    assert sdk.get(recipient, received_preview, package=package) == package
    deny(recipient, received_import, 'skill_share_review_changed', package=package)
    deny(recipient, received_import, 'skill_share_review_changed', package=package, reviewDigest=approved['digest'])
    assert not registry(recipient)
    installed = sdk.get(recipient, received_import, package=package, reviewDigest=package['digest'])
    [skill] = registry(recipient)
    assert not skill['enabled'] and skill['scopeMode'] == 'inherit'
    assert skill['selected']['resources'] == [] and skill['selected']['localPath'] == ''
    assert 'Check the public result' in skill['selected']['body'] and 'PRIVATE_' not in json.dumps(skill)
    assert len(peer.requests) == count

    sdk.get(recipient, 'skills.bind', scope='chat', scopeID='receiving-chat', mode='enable',
            **{key: installed[key] for key in ('source', 'package', 'version')})
    assert sdk.get(recipient, received_import, package=package, reviewDigest=package['digest']) == installed
    assert registry(recipient, 'chat', 'receiving-chat')[0]['enabled']
    assert not registry(recipient)[0]['enabled']
    assert run(sdk, recipient, peer, 'receiving-chat', 'text-only') == 'completed'
    assert any('Check the public result' in str(message.get('content')) for message in peer.requests[-1]['messages'])
    assert sdk.lib.dc_delete_chat(sender, chat.encode())
    deny(sender, export, 'skill_draft_source_unavailable', **review, reviewDigest=reviewed['reviewDigest'])
    assert registry(recipient, 'chat', 'receiving-chat')[0]['enabled']


if __name__ == '__main__':
    sdk = SDK(Path(sys.argv[1]))
    with tempfile.TemporaryDirectory(prefix='dunlin-skill-share-') as directory, Server(('127.0.0.1', 0), Peer) as peer:
        root = Path(directory)
        folders = [root / name for name in ('sender', 'recipient', 'work')]
        for folder in folders:
            folder.mkdir(mode=0o700)
        sender, recipient = (sdk.lib.dc_open(os.fsencode(folder)) for folder in folders[:2])
        assert sender and recipient
        peer.requests = []
        worker = threading.Thread(target=peer.serve_forever, daemon=True)
        worker.start()
        try:
            check(sdk, sender, recipient, folders[2], peer)
        finally:
            sdk.lib.dc_close(recipient)
            sdk.lib.dc_close(sender)
            peer.shutdown()
            worker.join()
    print('PASS reviewed portable projection, source fencing, isolated explicit import and preserved binding')
