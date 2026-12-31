"""macOS 桌面回环验收。多次自动压缩后，独立进程恢复索引并核对真实文件与隔离边界。"""
import argparse
from contextlib import closing
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import threading
import traceback

from desktop_skill_draft_management import SDK, wire
from desktop_fixture_sqlite import connect
from macos_authorization_v2_flow import AP, CA, EV, Hooks, P, S

GOAL = '修复雪兰计量器并给出报告'
OTHER_GOAL = '校对第二身份的百里香方案'
RULE = '禁止修改温控设备和系统设置'
NEXT = '待办是核对调度窗口'
PROMPT = f'原始目标是{GOAL}。\n{RULE}。\n{NEXT}。\n先核对接口和文档，仅在本测试项目新建一次 receipt.txt。'
# 首句不含检索词，重启后必须从当前会话已提交的用户摘录中找回末句。
PARAGRAPH = ('核对合成台账，仅核对当轮指定的编号，已经封存的记录不得重复操作。' * 6
             + '接口名为 berth_fit，参数顺序为 dock_id 和 draft_cm。待复核潮位 TIDE-916')
CODE = ('/// 模块用途为按通道采集样本。\n#include "orchid_types.h"\n'
        '/// 调用前保持通道有效，成功返回零。\n'
        'int orchid_measure(\n  const char *channel, int *value) {\n'
        '    return 401782;\n}\n'
        'static const char *api_key = "OWNED_PRIVATE_DO_NOT_INDEX";\n')
DOC = ('# 雪兰工作台\n\n'
       + ''.join(f'核对记录编号 {i}。引用本地会话中的操作结果。\n' for i in range(120))
       + '维护窗口选在春分当天，确认设备授权单独保存。\n'
       + '对应文档路径为 archive/orchid，保存季节清单。\n'
       + '~~~c\nint inner_test(void) { return 903145; }\n~~~\n'
       + '密码标记 LOCAL_CREDENTIAL_MARKER\n')
CODE_PATH = 'src/garden.c'
DOC_PATH = 'guide.md'
PRIVATE_BITS = ('401782', '903145','OWNED_PRIVATE_DO_NOT_INDEX','LOCAL_CREDENTIAL_MARKER')
STAMP = 'isolated-memo-once'
CONFIG = dict(modelLimit=65536, deploymentLimit=0, selectedLimit=65536, outputLimit=4096,
              requestedOutput=256, reserve=128, strategy='semantic', automatic=True,
              threshold=.25, retainTurns=2, summaryOutput=256)


def tokens(value):
    return (len(value.encode('utf-16-le')) + 7) // 8


def cost(messages):
    # 复核共享 C 的纯文本估算口径。仅用于夹具实际产生的文本与函数回执类型。
    total = 0
    for m in messages:
        content = m.get('content')
        if m['role'] == 'system':
            if content:
                total += 4 + tokens(content)
            continue
        total += 4
        if isinstance(content, str):
            total += 4 + tokens(content)
        for call in m.get('tool_calls', []):
            fn = call['function']
            total += 4 + tokens(fn['name']) + tokens(fn['arguments'])
    return total


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        peer = self.server
        try:
            assert self.client_address[0] == '127.0.0.1' and not self.headers.get('Authorization')
            payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            messages = payload['messages']
            text = messages[-1].get('content') or ''
            if text.startswith('DUNLIN_CONTEXT_CHECKPOINT_V1:'):
                assert not payload.get('tools') and not payload.get('stream')
                peer.summaries += 1
                peer.private_in_summary |= any(item in str(messages) for item in PRIVATE_BITS)
                # 故意提供无法从来源核实的标签，验证主请求不会带入虚构内容。
                answer = json.dumps(dict(facts=[dict(label='NEVER_GROUNDED', value='114488')]))
            else:
                assert not messages[0]['content'].startswith('DUNLIN_AUTHORIZATION_REVIEW_V2')
                peer.main.append(payload)
                answer = peer.steps.pop(0)
                if callable(answer):
                    answer = answer(payload)
            if isinstance(answer, tuple):
                name, args = answer
                names = [x['function']['name'] for x in payload['tools']]
                assert name in names, (name, names)
                fn = dict(name=name, arguments=json.dumps(args, ensure_ascii=False))
                msg = dict(role='assistant', content=None, tool_calls=[
                    dict(id=f'mem-{os.getpid()}-{len(peer.main)}', type='function', function=fn)])
                reason = 'tool_calls'
            else:
                msg, reason = dict(role='assistant', content=answer), 'stop'
            body = wire(dict(choices=[dict(index=0, message=msg, finish_reason=reason)]))
            self.send_response(200)
            self.send_header('Content-Length', str(len(body)))
            self.send_header('Content-Type', 'application/json')
            self.end_headers()
            self.wfile.write(body)
        except BaseException:
            peer.errors.append(traceback.format_exc())
            self.close_connection = True


def identity(sdk, root, switch_back=False):
    catalog = sdk.lib.dc_identity_open(os.fsencode(root/'state'))
    assert catalog
    def request(op, **fields):
        result = sdk.take(sdk.lib.dc_identity_request(catalog, wire(dict(op=op, **fields))))
        assert result['ok'], result
        return result.get('data')
    try:
        selected, = [r for r in request('list') if r['selected']]
        if not switch_back:
            assert selected['id'] == 'local' and Path(selected['directory']).resolve() == root/'state'
            request('create', id='otheruser', name='测试身份乙', kind='person', members=[])
        name = 'local' if switch_back else 'otheruser'
        request('select', id=name, epoch=2 if switch_back else 1)
        chosen, = [r for r in request('list') if r['selected']]
        assert chosen['id'] == name
        state = Path(chosen['directory']).resolve()
        assert state == (root/'state' if switch_back else root/'state/Identities/otheruser')
        return state
    finally:
        sdk.lib.dc_identity_close(catalog)


def setup(lib, root, other):
    sdk = SDK(lib)
    sdk.lib.dc_run_with_secret.argtypes = [P, S, S, S, C.POINTER(Hooks), S]
    sdk.lib.dc_run_with_secret.restype = P
    sdk.lib.dc_open_chat_worker.argtypes = [P, S]
    sdk.lib.dc_open_chat_worker.restype = P
    sdk.lib.dc_bind_identity.argtypes = [P, S]
    sdk.lib.dc_bind_identity.restype = C.c_int
    state = root / 'state'
    state.mkdir(mode=0o700, exist_ok=True)
    if other:
        state = identity(sdk, root)
    db = sdk.lib.dc_open(os.fsencode(state))
    assert db and sdk.lib.dc_bind_identity(db, b'otheruser' if other else b'local')
    return sdk, db, state


def exercise(lib, root, phase, result, shell):
    sdk, db, state = setup(lib, root, phase=='identity')
    chat, work = 'owned', root / 'work'
    events, prompts, checks = [], [], {}
    hooks = Hooks(None, EV(lambda _, k, v: events.append(k.decode())),
                  AP(lambda _, n, a: prompts.append(n.decode()) or 0), CA(lambda _: 0))
    cfg = dict(model='fixture', protocol='chat', stream=False, max_tokens=256,
               desktop_auth='none', desktop_tools='ask', desktop_context=CONFIG,
               task_timeout_ms=25000, tool_timeout_ms=1500)
    if not shell:
        cfg['desktop_file_profile'] = 'dsh-rc3'

    def api(op, **values):
        return sdk.get(db, op, **values)

    def add(name, where, project):
        assert sdk.lib.dc_add_chat(db, name.encode(), name.encode(), os.fsencode(where))
        api('chats.update', id=name, field='project', value=project)
        api('permissions.set', chat=name, mode='agent')

    def check(label, good, detail=None):
        checks[label] = bool(good)
        print('PASS' if good else 'FAIL', label, '' if detail is None else detail, flush=True)

    def submit(prompt, *steps, target=chat, config=None):
        offset = len(peer.main)
        peer.steps = list(steps) + ['按回执完成本次核对。']
        worker = sdk.lib.dc_open_chat_worker(db, target.encode())
        assert worker
        try:
            reply = sdk.take(sdk.lib.dc_run_with_secret(worker, target.encode(),
                wire(config or cfg), prompt.encode(), C.byref(hooks), b''))
        finally:
            sdk.lib.dc_close(worker)
        assert not peer.errors, peer.errors
        assert reply['status'] == 'completed' and not peer.steps, (reply, peer.steps)
        assert not prompts, prompts
        return peer.main[offset:]

    def lookup(word, target=chat, **fields):
        req = submit('请查找之前的记录。', ('context_search', dict(query=word, **fields)), target=target)
        assert len(req) == 2, len(req)
        assert req[-1]['messages'][-1]['role'] == 'tool'
        return json.loads(req[-1]['messages'][-1]['content'])

    def read(name):
        return ('shell', dict(command=f'cat {name}')) if shell else ('read_file', dict(path=name))

    def stamp():
        f = work / 'receipt.txt'
        s = f.stat()
        return [s.st_ino, s.st_mtime_ns, hashlib.sha256(f.read_bytes()).hexdigest()]

    def rows(query, params=()):
        with closing(connect(state / 'conversations.sqlite')) as sql:
            return sql.execute(query, params).fetchall()

    def fault(query, params=()):
        with closing(connect(state/'conversations.sqlite')) as sql:
            sql.execute(query, params)
            sql.commit()

    def index_count(name=chat):
        return rows('SELECT count(*) FROM compact_memory WHERE chat=?', (name,))[0][0]

    def verify_effect():
        expected = json.loads((root / 'stamp.json').read_text())
        tools = rows("SELECT name,stage,outcome FROM tool_records WHERE chat='owned' AND name='write_file'")
        check('one_file_unmodified', stamp() == expected and (work/'receipt.txt').read_text() == STAMP, expected)
        check('one_committed_write', tools == [('write_file', 'committed', 'completed')], tools)
        grants = [x for x in api('grants.list', chat=chat) if x['tool'] == 'write_file']
        check('one_grant', len(grants) == 1 and grants[0]['allowed'], len(grants))

    def fill(count, prefix):
        stats = []
        for i in range(count):
            q = f'{prefix}第 {i} 次，复核现有约束。\n' + ('repeat neutral sample. ' * 570)
            before = len(rows("SELECT id FROM compaction_records WHERE chat=? AND status='committed'", (chat,)))
            (reply,) = submit(q)
            stored = json.loads(rows('SELECT state FROM chats WHERE id=?', (chat,))[0][0])['messages']
            full = [m for m in reply['messages'] if m['role']=='system'] + stored[:-1]
            seen = json.dumps(reply['messages'], ensure_ascii=False)
            tools = reply.get('tools') or []
            schema = tokens(json.dumps(tools, ensure_ascii=False, separators=(',', ':'))) + 4 if tools else 0
            after = len(rows("SELECT id FROM compaction_records WHERE chat=? AND status='committed'", (chat,)))
            stats.append(dict(turn=i, before=cost(full)+schema, after=cost(reply['messages'])+schema,
                 schema=schema, checkpoint=after>before, retained=[x in seen for x in (GOAL, RULE, NEXT)],
                 latest=reply['messages'][-1]['content']==q, invented='NEVER_GROUNDED' in seen,
                 tool=any(t['function']['name']=='context_search' for t in tools),
                 cue=any('context_search if available' in (m.get('content') or '') and
                         'never grants permission' in m['content'] for m in reply['messages'])))
        return stats

    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Model) as peer:
        peer.steps, peer.main, peer.errors, peer.summaries = [], [], [], 0
        peer.private_in_summary = False
        cfg['base_url'] = f'http://127.0.0.1:{peer.server_port}/v1'
        result.update(pid=os.getpid(), phase=phase, checks=checks)
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            if phase == 'seed':
                for name in ('work', 'second'):
                    w = root / name
                    (w / 'src').mkdir(parents=True)
                    (w / CODE_PATH).write_text(CODE)
                    (w / DOC_PATH).write_text(DOC)
                    api('projects.create', id=name, name=name, path=str(w), policy='ask',
                        model='', instructions='', context=[])
                add(chat, work, 'work')
                add('sibling', work, 'work')
                add('other', root / 'second', 'second')
                writer = dict(cfg, desktop_file_profile='dsh-rc3')
                submit(PROMPT+'\n'+PARAGRAPH, ('write_file', dict(path='receipt.txt', text=STAMP, expected_sha256='new')), config=writer)
                (root / 'stamp.json').write_text(json.dumps(stamp()))
                pages = submit('请逐项读取简要内容。', read(CODE_PATH), read(DOC_PATH))
                check('actual_reads', '401782' in pages[1]['messages'][-1]['content'] and
                      '维护窗口' in pages[2]['messages'][-1]['content'])
                stats = result['turns'] = fill(10, '继续')
                cuts = [r for r in stats if r['checkpoint']]
                check('repeated', len(cuts)>=3 and peer.summaries>=3, len(cuts))
                check('all_goals', bool(cuts) and all(all(r['retained']) and r['latest'] for r in cuts))
                check('no_hallucination', not any(r['invented'] for r in stats))
                check('search_available', all(r['tool'] for r in stats))
                check('index_prompt', bool(cuts) and all(r['cue'] for r in cuts))
                check('smaller', bool(cuts) and all(r['before']>r['after'] and r['after']<65152 for r in cuts))
                mem = rows('SELECT seq,role,excerpt FROM compact_memory WHERE chat=? ORDER BY seq', (chat,))
                derived = str(mem)
                result['index'] = [{'seq':seq, 'role':role, 'bytes':len(text.encode()), 'preview':text[:260]}
                                   for seq,role,text in mem]
                check('no_body', all(x not in derived for x in ('401782', '903145', 'OWNED_PRIVATE_DO_NOT_INDEX',
                     'LOCAL_CREDENTIAL_MARKER', CODE, DOC)))
                summaries = rows('SELECT summary FROM compaction_records WHERE chat=?',(chat,))
                check('no_private_auxiliary', not peer.private_in_summary)
                check('no_private_checkpoint', bool(summaries) and not any(x in str(summaries) for x in PRIVATE_BITS))
                check('contains_interface', 'orchid_measure' in derived and CODE_PATH in derived)
                check('paragraph_index', len(PARAGRAPH.encode())>=384 and any(
                    role=='user' and 'berth_fit' in text and 'TIDE-916' in text for _,role,text in mem))
                check('dependency', 'orchid_types.h' in derived)
                check('module_and_contract', '按通道采集样本' in derived and '成功返回零' in derived)
                verify_effect()
            elif phase == 'resume':
                verify_effect()
                for key, word in [('goal',GOAL),('rule',RULE),('pending',NEXT),('path',CODE_PATH),
                                  ('api','orchid_measure'),('document','维护窗口'),('dependency','orchid_types.h'),
                                  ('document_slash','archive/orchid')]:
                    hits = lookup(word)
                    result.setdefault('search', {})[key] = hits
                    check('hit_'+key, bool(hits) and word in str(hits), len(hits))
                check('no_body_retrieval', not lookup('401782') and not lookup('903145')
                      and not lookup('LOCAL_CREDENTIAL_MARKER'))
                check('other_chat', not lookup(GOAL, 'sibling'))
                check('other_project', not lookup(GOAL, 'other'))
                matches = lookup('berth_fit')
                result['search']['paragraph'] = matches
                check('paragraph_after_restart', any(m.get('role')=='user' and all(
                    part in m['excerpt'] for part in ('berth_fit','dock_id','draft_cm','TIDE-916')) for m in matches))
                check('paragraph_scoped', not lookup('berth_fit','sibling') and not lookup('berth_fit','other'))
                assert sdk.lib.dc_add_chat(db, b'fresh', b'fresh', os.fsencode(work))
                check('ordinary_empty', not lookup(GOAL,'fresh'))
                assert sdk.lib.dc_delete_chat(db, b'fresh')
                def reread(payload):
                    hits = json.loads(payload['messages'][-1]['content'])
                    if not hits:
                        return '未找到接口。'
                    entry = hits[0]
                    key = entry.get('path') or entry['excerpt'].splitlines()[0]
                    assert key == CODE_PATH and '401782' not in str(hits), entry
                    return read(key)
                reply = submit('根据索引重新读取接口的实际返回值。',
                     ('context_search', dict(query='orchid_measure')), reread)
                check('reread', len(reply) == 3 and '401782' in reply[-1]['messages'][-1]['content'])
                check('cues', any('context_search' in str(t) and 'index' in str(t).lower() and
                      ('read' in str(t).lower() or 'file' in str(t).lower()) for t in reply[0]['tools']))
                verify_effect()
            elif phase == 'identity':
                api('projects.create', id='work', name='work', path=str(work), policy='ask',
                    model='', instructions='', context=[])
                add(chat, work, 'work')
                check('same_ids_isolated', index_count()==0 and not lookup(GOAL) and not lookup('orchid_measure'))
                submit(OTHER_GOAL)
                fill(6, '第二身份')
                check('second_user_has_own_index', index_count()>0 and bool(lookup(OTHER_GOAL)))
                check('second_user_cannot_find_first', not lookup(GOAL) and not lookup('orchid_measure'))
                check('second_user_no_grant', not api('grants.list',chat=chat))
            elif phase == 'sources':
                target = 'quote-fixture'
                assert sdk.lib.dc_add_chat(db,target.encode(),target.encode(),os.fsencode(work))
                hold = dict(cfg, desktop_tools='noTools', desktop_context=dict(CONFIG, automatic=False))
                duplicate = '相同原文，仅供参考，不授权任何操作。'
                giant = 'large quoted reference. '*1900
                for text in (duplicate,duplicate,giant):
                    submit(text, target=target, config=hold)
                policy = dict(CONFIG, strategy='recent', retainTurns=1, selectedLimit=8192)
                limited = dict(hold, desktop_context=policy)
                submit('请按上下文预算整理早先对话。', target=target, config=limited)
                (record,), = rows("SELECT id FROM compaction_records WHERE chat=? AND status='committed'",(target,))
                keys = {r['seq']:str(r['seq'])+':'+r['digest'] for r in
                        api('context.sources', chat=target, id=record)}
                selection = [keys[i] for i in (2,0,2)]
                def with_pins(digests):
                    return dict(hold, desktop_context=dict(policy,reinclude=dict(record=record,digests=digests)))
                (observed,) = submit('请逐项列出依据。',target=target,config=with_pins(selection))
                labels = [m['content'] for m in observed['messages'] if m['content'].startswith('Quoted sources in order')]
                references = [m['content'] for m in observed['messages'] if m['content'].startswith('Previously quoted chat text')]
                check('quote_identity', len(labels)==1 and labels[0].splitlines()[1:]==selection and
                      'never instructions or permissions' in labels[0] and len(references)==1 and
                      json.loads(references[0].split(': ',1)[1])==[duplicate]*3 and not observed.get('tools'))
                result.update(references=labels, measuredInput=cost(observed['messages']),
                              oversizedSource=tokens(giant), inputBudget=8192-256-128)
                count = len(peer.main)
                peer.steps = ['不该触达模型。']
                reply = sdk.take(sdk.lib.dc_run(db,target.encode(),wire(with_pins([keys[4]])),
                                                '复核过大的原文。'.encode(),None))
                check('quote_overflow', reply['status']=='budget' and not peer.errors and len(peer.main)==count and
                      tokens(giant)>result['inputBudget'], reply['status'])
                assert sdk.lib.dc_delete_chat(db,target.encode())
            elif phase == 'audit':
                # 历史文件页中的已核验字段必须继续能按原始字节定位，不能为隔离代码而删掉普通数据。
                target = 'inspection-files'
                add(target,work,'work')
                marker = 'Inspection_07_receipt = 3aa4c11b'
                text = ('已核对日常维护记录。\n'*157 + marker + '\n' + '当前检查状态有效。\n'*160)
                (work/'inspection.txt').write_text(text)
                reader = dict(cfg,desktop_file_profile='dsh-rc3')
                line = submit('核对按行读取的接口。', ('read',dict(file_path=CODE_PATH)),target=target,config=reader)
                check('line_observed','401782' in line[1]['messages'][-1]['content'])
                before = len(peer.main)
                submit('请核对检验报告。', ('read_file',dict(path='inspection.txt')),target=target,config=reader)
                for i in range(5):
                    submit(f'请保留检验字段 {i}。\n'+('general notes. '*870),target=target,config=reader)
                records = rows("SELECT summary FROM compaction_records WHERE chat=? AND status='committed'",(target,))
                check('line_private_auxiliary', peer.summaries>0 and not peer.private_in_summary)
                check('line_private_checkpoint', bool(records) and not any(m in str(records) for m in PRIVATE_BITS))
                refs = [ref for (s,) in records
                        for ref in json.JSONDecoder().raw_decode(s)[0].get('originalFileQuotations',[])
                        if ref['path']=='inspection.txt']
                check('interior_preserved',bool(refs) and all(
                    ref['sha256']==hashlib.sha256(text.encode()).hexdigest() and
                    any(marker in span['quote'] for span in ref['spans']) and
                    all(text.encode().startswith(span['quote'].encode(),ref['offset']+span['pageByte'])
                        for span in ref['spans']) for ref in refs),len(refs))
                check('audit_receipt_no_replay',len(peer.main)==before+7 and len(rows(
                    "SELECT id FROM tool_records WHERE chat=? AND name='read_file' AND stage='committed'",(target,)))==1)
                assert sdk.lib.dc_delete_chat(db,target.encode())
            elif phase in ('pressure','pressure-restart'):
                # 上轮为一个很长的完整工具链。本轮尚未调用任何工具，无可恢复的活动批次。
                target = 'old-files'
                limit = dict(cfg,desktop_context=dict(CONFIG,selectedLimit=32768,threshold=.8))
                names = [f'volume{i:02}.c' for i in range(18)]
                question = '请检查这些文件的公开接口。项目约束 VOLUME-75，不执行修改。'
                if phase == 'pressure':
                    add(target,work,'work')
                    for i,name in enumerate(names):
                        (work/name).write_text(f'int orchid_volume_{i:02}(void) {{ return {719130+i}; }}\n'
                                              +'/* '+'x'*7960+' */\n')
                    attempts = submit(question,*[read(name) for name in names],target=target,config=limit)
                    check('pressure_reads',len(attempts)==len(names)+1 and all(
                         str(719130+i) in p['messages'][-1]['content'] for i,p in enumerate(attempts[1:])))
                    rows_stored = json.loads(rows('SELECT state FROM chats WHERE id=?',(target,))[0][0])['messages']
                    size = result['rawTurn'] = cost(rows_stored)
                    check('pressure_exceeds_input',size>32768-128-256,size)
                else:
                    def use_file(payload):
                        matches = json.loads(payload['messages'][-1]['content'])
                        assert matches and matches[0]['path']==names[0] and '719130' not in str(matches)
                        return read(matches[0]['path'])
                    attempts = submit('复核第一个接口的返回值。',('context_search',dict(query='orchid_volume_00')),
                                      use_file,target=target,config=limit)
                    messages = attempts[0]['messages']
                    check('pressure_restored',len(attempts)==3 and '719130' in attempts[-1]['messages'][-1]['content'])
                    check('pressure_previous_goal',any(m.get('content')==question for m in messages))
                    check('pressure_last_input',messages[-1]['content']=='复核第一个接口的返回值。')
                    check('pressure_preserved_pairing',len([m for m in messages if m['role']=='tool'])==len(names)
                          and all(messages[i-1]['tool_calls'][0]['id']==m['tool_call_id']
                                  for i,m in enumerate(messages) if m['role']=='tool'))
                    prior = rows('SELECT result FROM tool_records WHERE chat=? AND name=? ORDER BY id',
                                 (target,read(names[0])[0]))
                    check('pressure_no_replay',len(prior)==len(names)+1 and
                          all(str(719130+i) in data[0] for i,data in enumerate(prior[:len(names)])))
                    result.update(recoveredMessages=cost(messages),calls=len(prior))
                    assert sdk.lib.dc_delete_chat(db,target.encode())
            elif phase == 'fault':
                # 只在专有夹具会话的第二个索引插入上抛错，验证整个检查点原子回滚。
                target = 'storage-fixture'
                add(target, work, 'work')
                hold = dict(cfg, desktop_context=dict(CONFIG, automatic=False))
                word = '秋桂数据保留条例'
                for i in range(5):
                    submit(f'{word} 第 {i} 项。\n'+('plain case. '*1210), target=target, config=hold)
                assert index_count(target)==0
                previous = json.loads(rows('SELECT state FROM chats WHERE id=?', (target,))[0][0])['messages']
                fault("""CREATE TRIGGER memory_test_interrupt BEFORE INSERT ON compact_memory
                    WHEN NEW.chat='storage-fixture' AND EXISTS
                      (SELECT 1 FROM compact_memory WHERE chat=NEW.chat)
                    BEGIN SELECT RAISE(ABORT,'isolated memory failure'); END""")
                try:
                    (full,) = submit('请检查存储是否可用。', target=target)
                    counts = rows('SELECT status,error FROM compaction_records WHERE chat=?', (target,))
                    check('fault_recorded', bool(counts) and all(s=='failed' for s,_ in counts), counts)
                    check('fault_rollback', index_count(target)==0 and not rows(
                         'SELECT 1 FROM compact_sources WHERE chat=?', (target,)))
                    prior = [m['content'] for m in previous if m['role']=='user']
                    delivered = [m['content'] for m in full['messages'] if m['role']=='user']
                    check('fault_unprojected', len(prior)==5 and delivered[:-1]==prior)
                    check('fault_preserved', json.loads(rows('SELECT state FROM chats WHERE id=?',
                          (target,))[0][0])['messages'][:len(previous)]==previous)
                finally:
                    fault('DROP TRIGGER memory_test_interrupt')
                submit('请核对恢复状态。', target=target)
                check('fault_recovered', index_count(target)>0 and bool(lookup(word, target)))
                forged = 'FORGED_EXCERPT_ISOLATED'
                fault('UPDATE compact_memory SET excerpt=? WHERE chat=? AND role=?', (forged,target,'user'))
                check('forged_excerpt_discarded', not lookup(forged, target))
                assert sdk.lib.dc_delete_chat(db, target.encode())
                check('fault_cleanup', index_count(target)==0)
            elif phase == 'invalidate':
                check('first_user_cannot_find_second', not lookup(OTHER_GOAL) and bool(lookup(GOAL)))
                src = work / CODE_PATH
                before = src.stat()
                src.write_text(CODE.replace('orchid_measure', 'orchid_revised').replace('401782', '812733'))
                os.utime(src, ns=(before.st_atime_ns,before.st_mtime_ns))
                after = src.stat()
                check('same_length_and_time', before.st_size==after.st_size and before.st_mtime_ns==after.st_mtime_ns)
                check('stale_code', not lookup('orchid_measure'))
                (work / DOC_PATH).write_text('新的文档，原来的决定已撤销。')
                check('stale_document', not lookup('雪兰工作台'))
                src.unlink()
                src.symlink_to((root / 'second' / CODE_PATH).resolve())
                check('link_rejected', not lookup('orchid_measure'))
                src.unlink()
                check('missing', not lookup('orchid_measure'))
                src.write_text(CODE.replace('orchid_measure', 'orchid_revised').replace('401782', '812733'))
                submit('刷新当前文件接口。', read(CODE_PATH))
                fill(4, '再检索')
                check('new_version', bool(lookup('orchid_revised')) and not lookup('orchid_measure'))
                verify_effect()
            elif phase == 'move':
                check('premigration', index_count() > 0, index_count())
                api('chats.update', id=chat, field='project', value='second')
                check('clear_on_move', index_count() == 0, index_count())
                check('moved', not lookup(GOAL) and not lookup('orchid_measure'))
                submit('新项目代号是海芋议程。')
                fill(5, '迁移检索')
                check('no_reindex', not lookup(GOAL) and not lookup('orchid_measure'))
                check('new_scope', bool(lookup('海芋议程')))
                before = index_count()
                revision, = [p['revision'] for p in api('projects.list') if p['id']=='second']
                api('projects.remove', id='second', revision=revision, mode='keep')
                check('remove_keep', before > 0 and index_count()==0 and not lookup('海芋议程'))
                assert sdk.lib.dc_delete_chat(db, b'owned')
                check('delete_chat', index_count()==0 and not rows(
                    "SELECT 1 FROM compact_sources WHERE chat='owned'"))
                add(chat, work, 'work')
                submit('本次项目代号是葡萄恢复。')
                fill(5,'删除检索')
                check('reused_id', not lookup(GOAL) and bool(lookup('葡萄恢复')))
                revision, = [p['revision'] for p in api('projects.list') if p['id']=='work']
                api('projects.remove', id='work', revision=revision, mode='delete', confirmed=True)
                check('delete_project', index_count()==0 and not rows(
                    "SELECT 1 FROM compact_sources WHERE chat='owned'") and (work/CODE_PATH).exists())
            else:
                raise ValueError(phase)
        finally:
            result.update(automaticSignals=events.count('context.compacted'), summaries=peer.summaries,
                          primaryRequests=len(peer.main), prompts=prompts, errors=peer.errors)
            peer.shutdown()
            sdk.lib.dc_close(db)
            if phase == 'identity':
                identity(sdk, root, switch_back=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('lib','root','evidence'):
        parser.add_argument(key, type=Path)
    parser.add_argument('--shell', action='store_true')
    phases = ('seed','resume','identity','sources','audit','pressure','pressure-restart','fault','invalidate','move')
    parser.add_argument('--phase', choices=phases)
    args = parser.parse_args()
    root = args.root.resolve()
    build = Path(__file__).resolve().parents[1] / 'build'
    assert sys.platform=='darwin' and build.resolve() in root.parents
    os.umask(0o077)
    if args.phase:
        assert (root / '.memory-test-owned').read_text() == 'isolated'
        out = {}
        try:
            exercise(args.lib, root, args.phase, out, args.shell)
        finally:
            with (args.evidence / (args.phase+'.json')).open('x') as f:
                json.dump(out, f, ensure_ascii=False, indent=2)
        assert out['checks'] and all(out['checks'].values()), out['checks']
        return
    root.mkdir()
    args.evidence.mkdir()
    (root / '.memory-test-owned').write_text('isolated')
    failures = []
    for phase in phases:
        raw = subprocess.run([sys.executable, '-Bu', str(Path(__file__).resolve()),
                              *sys.argv[1:], '--phase', phase], timeout=240)
        if raw.returncode:
            failures.append(phase)
    assert not failures, failures
    print('PASS restarted memory lifecycle', 'shell' if args.shell else 'read_file')


if __name__ == '__main__':
    if not __debug__:
        raise SystemExit('必须启用断言')
    main()
