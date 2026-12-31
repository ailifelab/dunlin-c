"""核对两种工具协议的内置提示与自定义覆盖，只使用隔离的无凭据配置。"""
import json
import os
from pathlib import Path
import sys
import tempfile
from desktop_skill_draft_management import SDK

assert __debug__ and sys.platform == 'darwin'
sdk = SDK(sys.argv[1])
with tempfile.TemporaryDirectory(prefix='dunlin-tool-channel-') as root:
    db = sdk.lib.dc_open(os.fsencode(root))
    assert db
    try:
        custom = '原样保留，工具操作必须核验。'
        records = [dict(id=p, name=p, model='local', maxOutput=256, endpoint='http://127.0.0.1:9/v1', protocolName=p,
                        authentication='none') for p in ('chat', 'responses')]
        records.extend([dict(row, id='own-' + row['id'], systemPrompt=custom) for row in records])
        revision = sdk.get(db, 'config.save', revision=0, providers=[], models=records)['revision']
        prompts = {row['id']: sdk.get(db, 'config.model', id=row['id'], revision=revision)['system_prompt']
                   for row in records}
        for key in ('chat', 'responses'):
            assert prompts['own-' + key] == custom
            assert 'absolute file paths' in prompts[key] and 'pending jobs with a returned job_id' in prompts[key]
            assert 'workspace-relative identifiers' in prompts[key] and 'expected_sha256' in prompts[key]
            assert 'project-relative file operands inside the command' in prompts[key]
            assert 'write_file or patch_file' not in prompts[key]
        assert 'native function call' in prompts['chat'] and 'as text' in prompts['chat']
        assert 'Use tools for requested actions.' in prompts['responses']
        print('PASS independent defaults, absolute paths, completed calls, custom prompts preserved')
        if len(sys.argv) == 3:
            # 可选复查比对实机请求和离线回放的提示前缀。
            base = Path(sys.argv[2])
            for i in range(3):
                request = json.loads((base / f'format3/0-{i}.json').read_bytes())
                assert request['messages'][0]['content'].split('\n\n', 1)[0] == prompts['chat']
            for name in ('switch-live', 'switch-tools'):
                request = json.loads((base / name / 'responses-2.json').read_bytes())
                assert request['input'][0]['content'].split('\n\n', 1)[0] == prompts['responses']
            print('PASS exact default prefixes, 3 Chat replay inputs and 2 captured Responses inputs')
    finally:
        sdk.lib.dc_close(db)
