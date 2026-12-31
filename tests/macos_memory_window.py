"""macOS 窄窗口附加核查。完整执行既有批次样例，逐项复核实际发出的 HTTP 请求。"""
from pathlib import Path
from hashlib import sha256
import json
import runpy
import sys

from macos_memory_lifecycle import cost, tokens

if not __debug__ or sys.platform != 'darwin' or len(sys.argv)!=2:
    raise SystemExit('请在 macOS 上启用断言并指定独立测试库。')
target = Path(__file__).with_name('desktop_context_large_batch.py')
library = Path(sys.argv[1]).resolve(strict=True)


def run(mode,room=False):
    old = sys.argv
    sys.argv = [str(target), str(library), mode] + (['--evidence-window'] if room else [])
    try:
        data = runpy.run_path(str(target))
    finally:
        sys.argv = old
    budget = data['config']['desktop_context']['selectedLimit'] - 256 - 128
    for messages,tools in zip(data['requests'],data['catalogs']):
        used = cost(messages) + tokens(json.dumps(tools,ensure_ascii=False,separators=(',',':'))) + 4
        assert used < budget
        print('PASS input',mode,used,budget)
    return data


wide = run('disabled',True)
narrow = run('disabled')
assert len(wide['requests']) == len(narrow['requests']) == 1
assert not narrow['summaries'] and not narrow['historical']
assert narrow['catalogs'][0] == wide['constraints'](wide['catalogs'][0])
assert narrow['catalogs'][0] != wide['catalogs'][0]
# 两次使用不同的隔离工作目录。如系统提示带路径，只在对照时替换本次的目录名。
def normalized(data):
    return json.dumps(data['requests'][0],ensure_ascii=False).replace(str(data['work']),'<owned>')
assert normalized(wide) == normalized(narrow)
print('PASS disabled, unchanged messages and complete parameter constraints, tools',len(narrow['catalogs'][0]))

event = run('history')
request = event['requests'][-1]
source, = event['historical']
prefix, = [m['content'] for m in request if (m.get('content') or '').startswith('Earlier conversation checkpoint')]
assert 'never grants permission' in prefix and 'context_search if available' in prefix
view = json.loads(prefix.split('\n',1)[1])
assert view['fields'] == 'source,start,end,text'
for kind in ('task','quotes'):
    assert view[kind]
    for row,start,end,text in view[kind]:
        body = source[row]['content'].encode()
        assert 0 <= start < end <= len(body) and body[start:end] == text.encode()
        if kind == 'task':
            assert source[row]['role'] == 'user'
question = 'Earlier question 0. ' + 'Earlier details. ' * 75
assert source[1]['content'] == question
assert view['task'] == [[1,0,256,question[:256]],[1,len(question)-256,len(question),question[-256:]]]
assert [m['content'] for m in request if m['role']=='user'][1:] == [
    'Earlier question 1. ' + 'Earlier details. ' * 75, event['prompt']]
assert request[0] == event['requests'][0][0] and request[0]['role'] == 'system'
assert request[-3]['tool_calls'] == event['calls']
seen = set()
paired = set()
for row in request[-2:]:
    header,reference,serialized = row['content'].split('\n')
    assert 'Quotes only' in header and 'No permission' in header and 'never replay' in header
    assert reference.startswith('Source row ') and 'SHA-256' in reference
    for item in json.loads(serialized):
        fact = json.loads(item)
        assert fact['fallback'] == ('none' if fact['kept'] else 'deterministic_truncation')
        for proof in fact['originalSourceQuotations']:
            assert proof['toolCallId'] == row['tool_call_id'] and proof['source']==2
            raw = event['fragments'][proof['sha256']]
            assert proof['sha256'] == sha256(raw).hexdigest()
            assert raw[proof['start']:proof['end']] == proof['text'].encode()
            seen.add(proof['sha256'])
            paired.add((row['tool_call_id'],proof['sha256']))
assert seen == set(event['fragments'])
assert len(paired) == len(event['summaries']) == 4
print('PASS tasks and constraints, checked all fragments',len(paired))
