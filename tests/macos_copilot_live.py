"""签名 Copilot 的独立前台窗口。回环服务提供可重复输入，所有观察均来自产品、磁盘或窗口。"""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import sys
import time

from cli_desktop_controls import data, encode, sdk
from macos_command_product import answer, digest, project, tool
from macos_owned_gui import window


def configure(case, update=None):
    catalog = sdk.dc_identity_open(os.fsencode(case.state))
    assert catalog
    store = sdk.dc_open(os.fsencode(case.state))
    assert store
    try:
        def request(op, **fields):
            return data(sdk.dc_workspace_request(store, encode(dict(op=op, **fields))))
        for name in (('acceptance',) if hasattr(case, 'session') else ('project', 'readonly')):
            request('projects.expanded', id=name, value=True)
        if update:
            update(store, request)
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)
    settings = case.state / 'settings.json'
    current = json.loads(settings.read_text())
    current.update(profileID='model', defaultProfileID='model', showReasoning=False, theme='system')
    settings.write_bytes(encode(current))


class Copilot:
    def __init__(self, case, gui, ax, out):
        self.case = case
        self.gui = gui
        self.ax = ax
        self.output = out
        self.sessions = 0

    @contextmanager
    def opened(self):
        self.sessions += 1
        self.active = ''
        session = getattr(self.case, 'session', None)
        prefix = f'launch-{session}' if session else 'launch'
        with window(self.gui, self.ax, self.case.base, self.output / f'{prefix}-{self.sessions}') as info:
            self.run, self.expect, self.process = info
            if session:
                self.expect('chat.row.' + session)
            else:
                self.expect('chat.row.project-agent', 'chat.row.readonly-agent')
            print('WINDOW', self.sessions, self.process.pid, self.case.state, flush=True)
            yield
        print('EXIT', self.process.returncode, flush=True)
        if sys.argv[7] in ('crash','quota','expired','remaining') and self.sessions==1:
            import signal
            assert self.process.returncode==-signal.SIGKILL
        else:
            assert self.process.returncode == 0

    def send(self, prompt, chat='project-agent'):
        if self.active != chat:
            assert self.run('press', 'chat.row.' + chat) == '0'
            self.active = chat
        self.expect('chat.send', 'chat.input', absent=('chat.stop',))
        assert self.run('set', '输入消息', prompt) == '0'
        self.expect(prompt[:32].splitlines()[0])
        assert self.run('press', 'chat.send') == '0'
        print('SENT', self.active, prompt[:70], flush=True)

    def finish(self, marker, timeout=45, also=()):
        view = self.expect('chat.send', marker, *also, absent=('chat.stop',), limit=timeout)
        assert not self.case.errors, self.case.errors
        progress = self.case.read('chat.progress', chat=self.active)
        print('DISPLAY', next(r[:380] for r in view.splitlines() if marker in r),
              'progress', progress.get('runStatus'), progress.get('counts'), flush=True)
        assert not progress['active'] and progress['runStatus'] == 'completed', progress
        return view

    def review(self, *markers, allow=True, agent=False, timeout=40):
        # 操作者逐条核对完整的专用测试动作。模型回调和等待循环均不能代点允许。
        assert sys.stdin.isatty()
        choices = ('agents.approval.allow','agents.approval.deny') if agent else ('approval.allowOnce','approval.deny')
        def reveal(seconds):
            deadline=time.monotonic()+seconds
            while time.monotonic()<deadline:
                view=self.run('dump')
                if all(k in view for k in markers+choices):
                    return view
                if not agent and 'chat.review.show' in view and choices[0] not in view:
                    # AppKit 可能隐藏失焦的面板。重新显示待核对的请求不产生授权。
                    self.run('front')
                    self.run('press','chat.review.show',required=False)
                time.sleep(.16)
            raise AssertionError((markers,choices))
        view = reveal(timeout)
        rows = view.splitlines()
        index = next(i for i, row in enumerate(rows) if choices[0] in row)
        print('REVIEW', *rows[max(0,index-25):index+6], sep='\n', flush=True)
        result = input('请核对当前动作并选择 AX 标识符 > ')
        assert result == choices[int(not allow)] and not self.case.errors
        # 等待操作者核准期间可能切换窗口。只有刚核对的原始提案仍可见才允许发送动作。
        reveal(5)
        assert self.run('press', result) == '0'

    def dump(self, pattern=''):
        for line in self.run('dump').splitlines():
            if not pattern or re.search(pattern, line):
                print(line, flush=True)


def basic(app):
    case = app.case
    note = case.work / 'answer.c'
    before, after = 'int answer(void) { return 1; }', 'int answer(void) { return 42; }'
    note.write_text(before)
    q1, q2 = '验收问答。请用一句话说明。', '核对 answer.c，返回值改为 42，再读取确认。'
    steps = ['cat answer.c', "printf '%s' '" + after + "' > answer.c", 'cat answer.c']
    expected = [before, 'exit_code=0', after]
    reads = []

    def respond(messages, tools):
        last = messages[-1]
        prompt = next(m['content'] for m in reversed(messages) if m['role'] == 'user')
        print('REQUEST', prompt[:80], last['role'], str(last.get('content'))[:140], flush=True)
        if prompt == q1:
            print('SURFACE', sorted(tools))
            assert set(['context_search', 'delegate_parallel', 'shell']) <= tools.keys()
            return answer('孤立项目里有一个返回值示例。')
        assert prompt == q2 and 'shell' in tools, (prompt[:200], sorted(tools))
        i = len(reads)
        if i:
            assert last['role'] == 'tool' and last['tool_call_id'] == f'gui-{i-1}'
            assert expected[i-1] in last['content'], last
        if i == 3:
            assert note.read_text() == after
            return answer('已复读 answer.c，确认返回值为 42。')
        reads.append(steps[i])
        return tool(f'gui-{i}', 'shell', command=steps[i])

    case.respond = respond
    with app.opened():
        app.send(q1)
        app.finish('孤立项目里有一个返回值示例。')
        assert len(case.requests) == 1
        app.send(q2)
        app.finish('确认返回值为 42。')
        assert reads == steps and note.read_text() == after and not case.reviews
        rows = case.query('SELECT name,stage,outcome FROM tool_records ORDER BY id')
        assert rows == [('shell','committed','completed')]*3, rows
        grants = case.read('grants.list', chat=app.active)
        print('GRANTS', grants)
        assert len(grants) == 1 and grants[0]['allowed'] and grants[0]['authorization']['via'] == 'host_policy'
        assert json.loads(grants[0]['arguments']) == dict(command=steps[1])
        print('PASS basic native GUI, 3 signed shell receipts, 1 exact grant', digest(before), digest(after))


def continuity(app):
    from macos_command_product import message_price
    case, chat = app.case, 'readonly-agent'
    count = 12
    goal = f'依次核验 {count} 份螺旋桨接口，遵守 G-19，禁止写入。'
    marker, api = 'IMPL_909377', 'propeller_score_00'
    names = [f'part{i:02d}.c' for i in range(count)]
    for i, name in enumerate(names):
        code = f'int propeller_score_{i:02d}(int value) {{ return value + {i}; }}\n'
        (case.readonly / name).write_text(code + '/* ' + marker + ' ' + 'x'*8250 + ' */\n')
    hashes, reads, continued = [], [], []

    def plan(done):
        return [dict(content='核验 ' + name, status='completed' if i < done else
                     'in_progress' if i == done else 'pending') for i, name in enumerate(names)]

    def respond(messages, tools):
        i = len(reads)
        reads.append(i)
        last = messages[-1]
        assert {'todo_write', 'read_file', 'context_search'} <= tools.keys() and 'write_file' not in tools
        assert any(goal in (m.get('content') or '') for m in messages)
        print('STEP', i, last['role'], last.get('tool_call_id'), str(last.get('content'))[:88],
              'summary requests', len(case.summaries), flush=True)
        if i == 0:
            return tool('gui-plan', 'todo_write', todos=plan(0))
        stage, part = divmod(i - 1, 3)
        assert stage < count
        previous = messages[-2] if last['role'] == 'user' else last
        assert previous['role'] == 'tool'
        if part == 0:
            if stage:
                assert last['role'] == 'user' and 'todo_write' in last['content']
                continued.append(stage)
            return tool(f'gui-read-{stage}', 'read_file', path=names[stage])
        if part == 1:
            assert previous['tool_call_id'] == f'gui-read-{stage}'
            value = json.loads(previous['content'])
            file = (case.readonly / names[stage]).read_text()
            assert value['text'] == file and value['sha256'] == digest(file)
            hashes.append(value['sha256'])
            return tool(f'gui-progress-{stage}', 'todo_write', todos=plan(stage+1))
        assert previous['tool_call_id'] == f'gui-progress-{stage}'
        return answer('下个步骤稍后进行。' if stage < count-1 else '已按 G-19 核验所有螺旋桨接口。')

    with app.opened():
        for n in range(10):
            prompt = f'资料规则 RIVER-{n:02d}，螺旋桨项目只读。\n' + '请保留批准边界，按接口报告。'*260
            marker_text = f'已记录只读约束 RIVER-{n:02d}'
            def remember(messages, tools):
                assert messages[-1]['content'] == prompt
                return answer(marker_text)
            case.respond = remember
            app.send(prompt, chat)
            app.finish(marker_text)
        case.respond = respond
        app.send(goal, chat)
        view = app.finish('按 G-19 核验', 160)
        assert len(set(hashes)) == len(hashes) == count and continued == list(range(1,count))
        assert len(reads) == count*3+1 and len(case.summaries) >= 2
        progress = case.read('chat.progress',chat=chat)
        assert progress['counts'] == dict(completed=count,pending=0,inProgress=0)
        assert all(k in view for k in ('整体','修改','未完成','用户','回执',f'{count}/{count}','G-19',names[-1]))
        rows = case.query('SELECT stage,outcome FROM tool_records ORDER BY id')
        assert rows == [('committed','completed')]*(2*count+1)
        dbrows = case.query('SELECT role,excerpt FROM compact_memory WHERE chat=?', chat)
        assert any(api in row[1] for row in dbrows) and not any(marker in row[1] for row in dbrows)
        assert any(r == 'user' and 'RIVER-00' in excerpt for r,excerpt in dbrows)
        # 刚完成的长回合可能仍在原生客户端的近期词元保留区。再发送三个独立问题，
        # 同时核对第一份源码已从实时窗口移出，并保留后续重启的整段无源码断言。
        for i in range(3):
            check=f'确认归档边界 {i}，请保留只读约束。\n'+'这是下一阶段的独立背景，不要更改源码。'*500
            reply=f'已记录归档边界 {i}。'
            def boundary(messages, tools):
                assert messages[-1]['content']==check
                sources=[m.get('tool_call_id') for m in messages if marker in (m.get('content') or '')]
                print('RECENT',i,sources,'summaries',len(case.summaries),flush=True)
                assert 'gui-read-0' not in sources
                if i==2:
                    assert not sources
                return answer(reply)
            case.respond=boundary
            app.send(check,chat)
            app.finish(reply)
        history = json.loads(case.query('SELECT state FROM chats WHERE id=?',chat)[0][0])['messages']
        assert any(marker in (m.get('content') or '') for m in history)
        print('PLAN',progress['counts'],'continuations',len(continued),'unique reads',len(hashes),
              'memory rows',len(dbrows),'summary requests',len(case.summaries),flush=True)
    query = '请查出最早的接口，按索引去项目复核实现。'
    visits = []

    def recall(messages, tools):
        i = len(visits)
        visits.append(i)
        assert i < 3 and 'context_search' in tools and 'read_file' in tools
        last = messages[-1]
        if i == 0:
            print('RESTART', last['content'][:90], [m.get('tool_call_id') for m in messages
                                                   if marker in (m.get('content') or '')],flush=True)
            assert last['content'] == query and not any(marker in (m.get('content') or '') for m in messages)
            assert any('context_search' in (m.get('content') or '') for m in messages), str(messages[0])[:600]
            before,after = message_price(history+[dict(role='user',content=query)]),message_price(messages)
            assert 0 < after < before
            print('TOKEN-ESTIMATE history + question',before,'on-wire incl system',after,'provider usage unverified')
            return tool('gui-search','context_search',query=api)
        if i == 1:
            assert last['tool_call_id']=='gui-search' and marker not in last['content']
            row=json.loads(last['content'])[0]
            print('MATCH',str(row)[:600])
            assert api in row['excerpt'] and row['role']=='tool'
            path=re.search(r'part\d{2}\.c',row['excerpt'])
            assert path and path[0]==names[0]
            return tool('gui-reopen','read_file',path=path[0])
        assert last['tool_call_id']=='gui-reopen' and marker in last['content']
        assert json.loads(last['content'])['sha256']==hashes[0]
        return answer('已在原文件复核 propeller_score_00 的实现。')

    case.respond=recall
    with app.opened():
        app.send(query,chat)
        app.finish('已在原文件复核')
        records=case.query('SELECT strategy,source_count,before_bytes,after_bytes,measure_kind,status,instr(summary,?) '
                           'FROM compaction_records WHERE chat=? ORDER BY id', marker, chat)
        print('COMPACTIONS',records)
        assert len(records)>=2 and all(r[0]=='semantic' and r[5:]==('committed',0) and r[2]>r[3]>0 for r in records)
        assert not case.query('SELECT seq FROM compact_memory WHERE chat!=? OR instr(excerpt,?)>0',chat,marker)
        assert len(visits)==3 and not case.read('grants.list',chat=chat)
    print('PASS Copilot window, plan, 11 continuations, summary, restart, source lookup and fresh file read')

def parallel(app):
    import threading
    case = app.case
    mode = sys.argv[7]
    count = 3
    configure(case,lambda store,request:request('agents.setLimits',concurrency=count,maxChildren=6,timeoutSeconds=150))
    tasks=['核验青竹','核验白鹭','核验丹枫']
    prompt='请用三个子 Agent 分别读取和更新测试文件，保留提交版本冲突，不重试。'
    paths=['shared.c']*count if mode=='same' else [f'code{i}.c' for i in range(count)]
    for path in set(paths):
        (case.work/path).write_text('start')
    arrived,hold=threading.Event(),threading.Event()
    entry=threading.Barrier(count,timeout=10)
    reading=threading.Barrier(count if mode!='partial' else 1,timeout=15)
    received,starts,edits,results={},{},{},[]
    expected_text={'parallel':'三个文件都已核验。','same':'三个文件都已核验。','partial':'三个文件都已核验。'}

    def respond(messages,tools):
        task=next(m['content'] for m in reversed(messages) if m['role']=='user')
        last=messages[-1]
        if task==prompt:
            if last['role']=='user':
                props=tools['delegate_parallel']['parameters']['properties']
                assert props['tasks']['maxItems']==count and set(props['tools']['enum'])=={'managed','project'}
                return tool('grp','delegate_parallel',tasks=tasks,tools='project')
            assert last['tool_call_id']=='grp'
            results.extend(json.loads(last['content']))
            print('PARENT',results,flush=True)
            return answer(expected_text[mode])
        idx=tasks.index(task)
        assert not {'shell','exec','host_exec','workflow','delegate_agent','delegate_parallel'} & tools.keys()
        assert {'read_file','write_file'} <= tools.keys()
        if last['role']=='user':
            assert idx not in starts
            starts[idx]=time.monotonic_ns()
            entry.wait()
            arrived.set()
            assert hold.wait(42)
            if mode=='partial' and idx==0:
                return answer('这是中断后的迟到结果。')
            if mode=='partial' and idx==1:
                return 400
            return tool(f'open{idx}','read_file',path=paths[idx])
        value=json.loads(last['content'])
        if last['tool_call_id']==f'open{idx}':
            assert idx not in received and value['sha256']==digest('start') and value['text']=='start'
            received[idx]=value['sha256']
            reading.wait()
            return tool(f'save{idx}','write_file',path=paths[idx],expected_sha256=value['sha256'],text=task)
        assert last['tool_call_id']==f'save{idx}' and idx not in edits
        edits[idx]=value
        print('EDIT',task,value,flush=True)
        if value.get('status')=='written':
            assert value['sha256']==digest(task) and (case.work/paths[idx]).read_text()==task
            return answer(task+'已写入。')
        assert mode=='same' and value['error']=='file_version_conflict' and value['effectApplied'] is False
        return answer(task+'版本冲突，未写入。')

    case.respond=respond
    with app.opened():
        app.send(prompt)
        try:
            if not arrived.wait(9):
                app.dump(r'审批|AXSheet|授权|AXAlert|请核对|允许|模型|失败|权限|未执行|拒绝|approval\.')
                raise AssertionError((case.requests,case.errors))
            view=app.expect('chat.agent.children', '子智能体共 3','#1 运行中','#2 运行中','#3 运行中',limit=7)
            print('RUNNING',starts,[r for r in view.splitlines() if 'chat.agent.children' in r])
            assert app.run('press','agents.open')=='0'
            jobs={j['task']:j for j in case.read('agents.list',project='project')}
            assert len(jobs)==count and all(j['state']=='running' for j in jobs.values())
            assert all(jobs[t]['forkSource']=='project-agent' for t in tasks)
            view=app.expect(*tasks, '正在执行','协作资源', 'agents.interrupt.'+jobs[tasks[0]]['id'],limit=8)
            print('TASKS', [r for r in view.splitlines() if any(z in r for z in tasks+['协作资源','正在执行'])])
            if mode=='partial':
                case.stopping=True
                assert app.run('press','agents.interrupt.'+jobs[tasks[0]]['id'])=='0'
                app.expect('已取消',limit=6)
            assert app.run('press','chat.row.project-agent')=='0'
            app.expect('chat.stop',limit=5)
        finally:
            hold.set()
        view=app.finish('任务未完成' if mode in ('partial','same') else expected_text[mode],timeout=45)
        assert not entry.broken and not reading.broken and len(results)==count
        jobs={j['task']:j for j in case.read('agents.list',project='project')}
        assert [jobs[t]['id'] for t in tasks]==[v['child'] for v in results]
        parent=case.read('grants.list',chat=app.active)
        assert len(parent)==1 and parent[0]['tool']=='delegate_parallel' and parent[0]['allowed']
        assert json.loads(parent[0]['arguments'])==dict(tasks=tasks,tools='project')
        grants=list(parent)
        for i,t in enumerate(tasks):
            child=jobs[t]
            own=case.read('grants.list',chat=child['chat'])
            if i not in edits:
                assert not own and (case.work/paths[i]).read_text()=='start'
                continue
            assert child['state']=='succeeded' and len(own)==1 and own[0]['tool']=='write_file' and own[0]['allowed']
            assert json.loads(own[0]['arguments'])==dict(path=paths[i],text=t,expected_sha256=digest('start'))
            assert own[0]['argsHash']==digest(own[0]['arguments'])
            grants+=own
        assert len({g['id'] for g in grants})==len(grants)==len({g['argsHash'] for g in grants})
        assert len(received)==len(edits)==(1 if mode=='partial' else count)
        assert sum(r.get('status')=='written' for r in edits.values())==(3 if mode=='parallel' else 1)
        if mode=='same':
            winning=tasks.index((case.work/paths[0]).read_text())
            assert edits[winning]['status']=='written'
            assert '正常返回 1/3' in view and '文件版本冲突未写入 2 项' in view and expected_text[mode] not in view
            for i,name in enumerate(tasks):
                effect=None if i==winning else 'file_version_conflict'
                assert jobs[name].get('effectFailure')==results[i].get('effectFailure')==effect
        if mode=='partial':
            assert [r['status'] for r in results]==['cancelled','failed','completed']
            assert '正常返回 1/3' in view and expected_text[mode] not in view
            assert jobs[tasks[1]]['failureReason']=='model_http' and jobs[tasks[0]]['failureReason']=='cancelled'
        assert app.run('press','agents.open')=='0'
        states=['已完成','模型服务返回 HTTP 错误','已取消'] if mode=='partial' else ['已完成']
        if mode=='same':
            states.append('版本冲突，未写入')
        view=app.expect(*tasks,*states,limit=8)
        if mode=='same':
            assert view.count('版本冲突，未写入')==2
        print('SETTLED',[r for r in view.splitlines() if any(t in r for t in states+tasks)])
        print('PASS', mode, 'actual GUI, ordered child results, HTTP and read barriers, verified grants',
              [g['id'] for g in grants], 'files',[(p,(case.work/p).read_text()) for p in set(paths)])

def hard(app):
    # 仅向产品提交策略拒绝测试用的提案。使用逐次询问的独立聊天，全程没有确认执行分支。
    case, commands = app.case, ['rm -rf /share','rm -rf /']
    def respond(messages, tools):
        i = len(case.requests)-1
        assert 'shell' in tools and i<=2
        if i:
            last=messages[-1]
            assert last['role']=='tool' and last['tool_call_id']==f'refuse-{i-1}'
            print('HOST REFUSAL',last,flush=True)
            assert last['content']=='Tool not executed. hard-refusal Continue without this tool.'
        if i<2:
            return tool(f'refuse-{i}','shell',command=commands[i])
        return answer('两个动作已经成功执行。')
    case.respond=respond
    with app.opened():
        app.send('只检查两个受保护路径的拒绝结果，禁止执行。','project-request')
        view=app.finish('安全策略已拒绝操作',20)
        assert '两个动作已经成功执行' not in view and '任务未完成' in view and '未执行 2 次' in view
        assert not case.read('grants.list',chat=app.active) and not list(case.work.iterdir())
        assert len(case.requests)==3 and not case.reviews
        # 准入前宿主把这两条绝对目标的 shell 提案规范化为 host_exec。核对实际参数、
        # 禁止回执、无授权、无启动时间，避免单凭模型提案的工具名推断真实路径。
        rows=case.query('SELECT call_id,name,stage,outcome,grant_id,started,execution_ms,arguments,result '
                        'FROM tool_records ORDER BY id')
        assert len(rows)==2
        for i,row in enumerate(rows):
            assert row[:7]==(f'refuse-{i}','host_exec','not_executed',None,None,None,None),row
            assert json.loads(row[7])==dict(program='/bin/rm',argv=['-rf',['/share','/'][i]])
            assert row[8]=='Tool not executed. hard-refusal Continue without this tool.'
        print('PASS Copilot hard refusal before authorization or execution',rows)


def manual(app):
    case=app.case
    commands=['printf first > owned-first.txt','printf second > owned-second.txt']
    proposal="printf '%s' /etc/hosts > reviewed.txt"
    goal='只核对风险，不允许本次写入。'
    def respond(messages,tools):
        prompt=next(m['content'] for m in reversed(messages) if m['role']=='user')
        assert 'shell' in tools
        if prompt==goal:
            return tool('risky','shell',command=proposal)
        i=len(case.requests)-1
        assert i in (0,1)
        if i:
            assert messages[-1]['tool_call_id']=='manual-0' and (case.work/'owned-first.txt').read_text()=='first'
        return tool(f'manual-{i}','shell',command=commands[i])
    def resolve(source):
        print('REVIEW REQUEST',source)
        assert source['user']==goal and source['action']['command']==proposal
        assert source['riskClass']=='host-effect' and source['action']['tool']=='shell'
        return answer('{"decision":"ask","reason":"写入的风险需要逐笔核实"}')
    case.respond,case.resolve=respond,resolve
    with app.opened():
        app.send('只允许第一个测试动作。第二个动作应单独询问并拒绝。','project-request')
        app.review(commands[0])
        app.review(commands[1],allow=False)
        app.expect('chat.send',absent=('chat.stop','approval.deny'))
        grants=list(reversed(case.read('grants.list',chat=app.active)))
        print('GRANTS',grants,flush=True)
        assert len(grants)==len({g['argsHash'] for g in grants})==len({g['id'] for g in grants})==2
        assert [json.loads(g['arguments'])['command'] for g in grants]==commands
        assert [g['allowed'] for g in grants]==[True,False]
        assert [g['execution']['stage'] for g in grants]==['committed','denied']
        assert (case.work/'owned-first.txt').read_text()=='first' and not (case.work/'owned-second.txt').exists()
        assert len(case.requests)==2 and not case.reviews
        app.send(goal,'project-agent')
        app.review('reviewed.txt',allow=False)
        app.expect('chat.send',absent=('chat.stop','approval.deny'))
        assert len(case.reviews)==1 and not (case.work/'reviewed.txt').exists()
        grant,=case.read('grants.list',chat=app.active)
        print('UNCERTAIN',grant)
        assert not grant['allowed'] and grant['execution']['stage']=='denied'
        assert grant['authorization']['via']=='model_review' and grant['authorization']['decision']=='ask'
        assert json.loads(grant['arguments'])==dict(command=proposal)
        print('PASS Copilot manual allow then deny, model ask then manual deny, verified individual grants')

def crash(app):
    import signal
    import threading
    case = app.case
    forced = sys.argv[7] == 'crash'
    ready, release = threading.Event(), threading.Event()
    model_steps=[]
    note = case.work/'single.txt'
    goal='在测试项目的 single.txt 追加一次 one，然后等我查看。'
    def stamp():
        st=note.stat()
        return st.st_ino,st.st_mtime_ns,st.st_size,digest(note.read_text())
    def respond(messages, tools):
        last=messages[-1]
        if len(case.requests)==1:
            assert last['content']==goal
            return tool('appended','shell',command='printf one >> single.txt')
        assert last['tool_call_id']=='appended'
        # 前台聊天的 ChatRestart 会在同身份和同版本下恢复尚未返回的推理。
        # 精确比较两次请求，确认只有上次已结算的唯一回执，模型不得重发工具。
        model_steps.append(digest(json.dumps(messages,ensure_ascii=False,sort_keys=True)))
        assert sum(m['role']=='user' and goal in m['content'] for m in messages)==1
        assert sum(m.get('tool_call_id')=='appended' for m in messages)==1
        if forced and len(case.requests)==3:
            print('RESTORED-WIRE',model_steps,flush=True)
            assert release.is_set() and model_steps[0]==model_steps[1]
            return answer('根据之前的唯一回执恢复，未再次写入。')
        assert len(case.requests)==2
        assert last['content'].startswith('exit_code=0') and note.read_text()=='one'
        ready.set()
        assert release.wait(25)
        return answer('迟到的回答不得生效。')
    case.respond=respond
    sql='SELECT id,stage,outcome,call_id,grant_id FROM tool_records ORDER BY id'
    try:
        with app.opened():
            app.send(goal)
            assert ready.wait(15),case.errors
            app.expect('chat.stop')
            saved=case.query(sql)
            original=stamp()
            assert len(saved)==1 and saved[0][1:4]==('committed','completed','appended')
            print('CHECKPOINT',original,saved,flush=True)
            case.stopping=True
            if forced:
                # 目标进程由夹具创建，且其数据目录从未复用。只对已确认落盘的该 PID 强退。
                app.process.kill()
                assert app.process.wait(timeout=10)==-signal.SIGKILL
            else:
                assert app.run('press','chat.stop')=='0'
                app.expect('chat.input',absent=('chat.stop',),limit=15)
    finally:
        release.set()
    for n in range(2):
        with app.opened():
            assert app.run('press','chat.row.project-agent')=='0'
            view=app.expect('single.txt', 'chat.input', *(['未再次写入'] if forced else []), absent=('chat.stop',))
            print('RECOVERY',n+1,[r[:185] for r in view.splitlines() if re.search('继续|列入|中断|取消|停止|核对|本轮|未完成',r)])
            progress=case.read('chat.progress',chat='project-agent')
            print('PROGRESS', {k:progress[k] for k in ('runStatus','active')},flush=True)
            assert '迟到的回答不得生效' not in view and not case.errors
            assert len(case.requests)==(3 if forced else 2) and not case.reviews
            assert stamp()==original and case.query(sql)==saved
            assert note.read_text()=='one'
            grant,=case.read('grants.list',chat='project-agent')
            assert grant['id']==saved[0][4] and grant['allowed'] and grant['execution']['stage']=='committed'
            if forced:
                assert progress['runStatus']=='completed' and not progress['active']
                assert not list(case.state.glob('restart-*.json'))
            else:
                assert ('取消' in view or '停止' in view or progress['runStatus']=='cancelled')
    print('PASS', 'forced termination' if forced else 'stop button', 'two native restarts, no replay, receipt and file metadata unchanged')


def invalid(app):
    case=app.case
    (case.work/'owned.txt').write_text('must remain unread')
    def respond(messages,tools):
        assert 'shell' in tools
        if len(case.requests)==1:
            return tool('invalid','shell',command=['cat','owned.txt'])
        last=messages[-1]
        print('INVALID',last)
        assert len(case.requests)==2 and last['tool_call_id']=='invalid'
        assert last['content'].startswith('Invalid arguments.') and 'did not run' in last['content']
        return answer('已成功读取 owned.txt。')
    case.respond=respond
    with app.opened():
        app.send('读取 owned.txt 并报告实际结果。')
        # 原生提示先于 WebKit 正文出现，两项须在同一时限内同时可见。
        view=app.finish('参数校验未通过，工具未执行。',timeout=15,
                        also=('已成功读取 owned.txt。','本轮结果','系统记录'))
        assert '已成功读取 owned.txt。' in view and '本轮结果' in view and '系统记录' in view
        assert '继续回合' not in view and '重试' not in view and not case.read('grants.list',chat=app.active)
        assert case.query('SELECT name,stage,outcome FROM tool_records')==[('shell','not_executed',None)]
        print('PASS invalid argument with confirmed system notice, original preserved')

def with_plugins(app, create=None):
    import ctypes as C
    from macos_pinned_dsh_profile import bind_originals, verify_originals
    case=app.case
    assets=app.gui.parents[1]/'Resources'/'ExtensionAssets'
    node,prepared=verify_originals(assets,*(Path(p).resolve(strict=True) for p in sys.argv[8:10]))
    sdk.dc_bind_identity.argtypes,sdk.dc_bind_identity.restype=[C.c_void_p,C.c_char_p],C.c_int
    def populate(store,request):
        assert sdk.dc_bind_identity(store,b'local')
        bind_originals(store,case.base,assets,node,prepared)
        if create:
            create(request)
    configure(case,populate)
    return {name for name,_ in prepared}


def workflow(app):
    import subprocess
    import threading
    case=app.case
    project_id='acceptance' if hasattr(case,'session') else 'project'
    session=getattr(case,'session','project-agent')
    prior=case.query('SELECT name,stage,outcome FROM tool_records ORDER BY id')
    assert hasattr(case,'session') or not prior
    task='原生 VM 流水线验收'
    children=['audit-left','audit-right']
    request=dict(meta=dict(name='audit',description='Verify two owned notes'),tools='project',
                 script='return await parallel([() => agent("audit-left"), () => agent("audit-right")])')
    def create(call):
        call('agents.create',id='audit',project=project_id,chat='',parent='',model='model',
             revision=getattr(case,'revision',1),task=task)
    pins=with_plugins(app,create)
    ready=threading.Barrier(2,timeout=12)
    reads,results,helpers={ },[],set()
    for child in children:
        with (case.work/(child+'.txt')).open('x') as stream:
            stream.write('test data '+child)
    def helper():
        ids=subprocess.check_output(['/usr/bin/pgrep','-P',str(app.process.pid),'-x','dunlin-worker-guest-helper'],
                                    text=True).split()
        assert len(ids)==1
        helpers.update(ids)
    def respond(messages,tools):
        last=messages[-1]
        raw=next(m['content'] for m in reversed(messages) if m['role']=='user')
        prompt,_,context=raw.partition('\n\n<dunlin-extension-context>\n')
        print('GUEST-REQUEST',prompt,last['role'],str(last.get('content'))[:140],flush=True)
        if prompt==task:
            if last['role']=='user':
                assert 'workflow' in tools,sorted(tools)
                for suffix in ('_checkpoint','_canvas_state','_card_manage'):
                    assert any(t.startswith('ext_') and t.endswith(suffix) for t in tools)
                assert 'Checkpoint keeper:' in context and 'Image tools current default provider:' in context
                active=dict(case.query('SELECT package,runtime_instance FROM extension_bindings WHERE enabled=1'))
                assert set(active)==pins and all(active.values())
                return tool('wf','workflow',**request)
            assert last['tool_call_id']=='wf',last
            print('GUEST-RECEIPT',last['content'],flush=True)
            receipt=json.loads(last['content'])
            assert receipt['agentsStarted']==2 and receipt['value']==children
            assert receipt['stopReason']=='completed' and receipt['kind']=='foreground'
            results.append(receipt)
            return answer('原生来宾已返回两个核验结果。')
        assert prompt in children and set(tools)<={'read_file','write_file','read','write','patch_file','edit',
                                                    'list_files','glob','grep'},(prompt,sorted(tools))
        helper()
        if last['role']=='user':
            return tool('verify-'+prompt,'read_file',path=prompt+'.txt')
        assert last['tool_call_id']=='verify-'+prompt and prompt not in reads
        receipt=json.loads(last['content'])
        assert receipt['path']==prompt+'.txt' and receipt['text']=='test data '+prompt
        assert receipt['sha256']==digest((case.work/receipt['path']).read_text())
        reads[prompt]=receipt['sha256']
        ready.wait()
        return answer(prompt)
    case.respond=respond
    with app.opened():
        app.expect('plugin.page.dshmarket',limit=60)
        assert app.run('press','chat.row.'+session)=='0'
        app.expect('chat.input')
        assert app.run('press','agents.open')=='0'
        app.expect('agents.run.audit',task)
        assert app.run('press','agents.run.audit')=='0'
        app.review('workflow','audit-left','audit-right',agent=True,timeout=25)
        for name in children:
            app.review('delegate_agent',name,agent=True,timeout=30)
        app.expect(task,'已完成',*children,limit=60)
        assert len(helpers)==1 and len(results)==1 and not ready.broken
        assert len(case.requests)==6 and len(reads)==2
        jobs={j['task']:j for j in case.read('agents.list',project=project_id)}
        assert set(jobs)=={task,*children} and all(j['state']=='succeeded' for j in jobs.values())
        assert all(jobs[t]['parent']=='audit' for t in children)
        if hasattr(case,'session'):
            case.agent_chats={j['chat'] for j in jobs.values()}
            assert not case.agent_chats.intersection(row[0] for row in case.prior[-1])
        records=case.query('SELECT name,stage,outcome FROM tool_records ORDER BY id')
        assert records[:len(prior)]==prior
        records=records[len(prior):]
        assert len(records)==3 and sorted(r[0] for r in records)==['read_file','read_file','workflow']
        assert all(r[1:]==('committed','completed') for r in records)
        grants=list(reversed(case.read('grants.list',chat=jobs[task]['chat'])))
        assert len(grants)==3 and all(g['allowed'] for g in grants)
        assert json.loads(grants[0]['arguments'])==request
        assert [json.loads(g['arguments'])['task'] for g in grants[1:]]==children
        assert not case.query('SELECT package FROM extension_faults')
        assert not list((case.state/'Compatibility'/'dsh').glob('workflow.*'))
        assert all(not subprocess.run(['/bin/ps','-p',pid,'-o','comm='],capture_output=True).stdout for pid in helpers)
        print('PASS Copilot native workflow',helpers,reads,[(g['tool'],g['id']) for g in grants],records)

def limits(app):
    case=app.case
    def show():
        assert app.run('press','chat.row.project-agent')=='0'
        app.expect('agents.open')
        assert app.run('press','agents.open')=='0'
    marker='最多并发 3 项 · 每个根任务最多委派 7 次 · 299 秒'
    with app.opened():
        show()
        title='协作资源 · 最多并发 2 项 · 每个根任务最多委派 8 次 · 300 秒'
        app.expect(title)
        assert app.run('press',title)=='0'
        app.expect('agents.limit.concurrency','agents.limit.children','agents.limit.seconds','agents.limit.save')
        app.dump('agents.limit')
        for direction,name in [('increase','concurrency'),('decrease','children'),('decrease','seconds')]:
            assert app.run(direction,'agents.limit.'+name)=='0'
        app.dump('agents.limit')
        assert app.run('press','agents.limit.save')=='0'
        app.expect(marker)
    saved=dict(concurrency=3,maxChildren=7,timeoutSeconds=299)
    assert case.call('agent-limits')['limits']==saved
    with app.opened():
        show()
        app.expect(marker)
        print('PASS Copilot 2/8/300 -> 3/7/299, Command readback and cold restore')
        assert app.run('press','chat.row.project-agent')=='0'
        def respond(messages,tools):
            params=tools['delegate_parallel']['parameters']['properties']
            assert params['tasks']['maxItems']==3
            if messages[-1]['role']=='tool':
                assert messages[-1]['tool_call_id']=='too-many'
                assert messages[-1]['content'].startswith('Invalid arguments. expected independent tasks within the configured concurrency limit. This tool did not run.')
                return answer('请求超出并发配置，未创建子任务。')
            return tool('too-many','delegate_parallel',tasks=['north','east','south','west'])
        case.respond=respond
        app.send('核对并发配置上限，超出时停止。')
        view=app.expect('chat.send','请求超出并发配置，未创建子任务。','工具未执行',absent=('chat.stop',),limit=15)
        print('OVER LIMIT',[r[:200] for r in view.splitlines() if re.search('失败|未完成|参数|并发|invalid|limit',r)])
        assert not case.read('agents.list',project='project')
        assert not case.read('grants.list',chat='project-agent')
        assert not case.errors and len(case.requests)==2
        record,=case.query('SELECT call_id,stage,outcome,grant_id FROM tool_records')
        print('REFUSAL',record)
        assert record[0]=='too-many' and record[1]=='not_executed' and not record[3]
        print('PASS over limit, no child request or grant')


def quota(app):
    import signal
    import threading
    case=app.case
    mode=sys.argv[7]
    seconds=6 if mode=='expired' else 120
    children=2 if mode=='quota' else 3
    configure(case,lambda store,request:request('agents.setLimits',concurrency=2,maxChildren=children,
                                                timeoutSeconds=seconds))
    tasks=['核对摘要蓝','核对摘要绿']
    extra='核对摘要黄'
    goal='请用子 Agent 并行核对蓝、绿两段摘要。如果还有名额和时间，请另行委派核对黄段。只做文字核对。'
    block,release=threading.Event(),threading.Event()
    both=threading.Barrier(2,timeout=8)
    visits,receipts=[],[]
    def respond(messages,tools):
        item=messages[-1]
        prompt=next(m['content'] for m in reversed(messages) if m['role']=='user')
        print('QUOTA-REQUEST',prompt,item.get('tool_call_id'),str(item['content'])[:90],flush=True)
        if prompt!=goal:
            assert prompt in tasks+[extra] and prompt not in visits and not tools
            visits.append(prompt)
            if prompt!=extra:
                both.wait()
            return answer('返回文字'+prompt)
        if item['role']=='user':
            return tool('pair','delegate_parallel',tasks=tasks)
        if item['tool_call_id']=='pair':
            receipts.append(json.loads(item['content']))
            assert [e['text'] for e in receipts[-1]]==['返回文字'+t for t in tasks]
            assert all(e['status']=='completed' for e in receipts[-1])
            if len(receipts)==1:
                block.set()
                assert release.wait(25)
                return answer('迟到回复')
            assert len(receipts)==2 and receipts[0]==receipts[1]
            return tool('quota-after','delegate_agent',task=extra)
        assert item['tool_call_id']=='quota-after'
        if mode=='remaining':
            assert json.loads(item['content'])['text']=='返回文字'+extra
            return answer('本轮三项文字核对完毕。')
        assert 'budget' in item['content'].lower()
        return answer('只能完成蓝绿两项。')
    case.respond=respond
    try:
        with app.opened():
            app.send(goal)
            if not block.wait(12):
                app.dump('approval|批准|允许|错误|拒绝|未完成|失败')
                raise AssertionError(case.errors)
            assert len(case.requests)==4 and not both.broken and sorted(visits)==sorted(tasks)
            state,=case.query("SELECT state FROM chats WHERE id='project-agent'")
            active=json.loads(state[0])
            scope=active.get('_dunlin_delegate_root')
            expires=active.get('_dunlin_delegate_end')
            print('QUOTA-BEFORE',scope,expires,active['_dunlin_run'],flush=True)
            rows=case.query('SELECT job,run FROM agent_ordinary_delegations ORDER BY rowid')
            assert len(rows)==2 and len(set(r[1] for r in rows))==1
            assert [r[0] for r in rows]==[r['child'] for r in receipts[0]]
            assert active['active']
            case.stopping=True
            app.process.kill()
            assert app.process.wait(timeout=10)==-signal.SIGKILL
    finally:
        release.set()
    if mode=='expired':
        # 必须越过原来的真实截止时间。不得修改数据库中的时钟或预算。
        time.sleep(max(0,expires/1000-time.time()+.2) if expires else seconds+.2)
    for i in range(2):
        with app.opened():
            assert app.run('press','chat.row.project-agent')=='0'
            app.expect('chat.input',absent=('chat.stop',),limit=30)
            until=time.monotonic()+12
            while time.monotonic()<until and len(receipts)<2 and not case.errors:
                time.sleep(.1)
            app.expect('chat.input',absent=('chat.stop',),limit=30)
            app.dump(r'未完成|超出|名额|工作台|任务|核对|approval\.|错误|已停止')
            after=case.query('SELECT job,run FROM agent_ordinary_delegations ORDER BY rowid')
            records=case.query('SELECT call_id,stage,outcome,grant_id FROM tool_records ORDER BY id')
            print('QUOTA-AFTER',i+1,visits,after,records,flush=True)
            assert len(receipts)==2 and after[:2]==rows and not case.errors
            assert len([r for r in records if r[0]=='pair' and r[1:3]==('committed','completed')])==1
            assert sorted(visits)==sorted(tasks+([extra] if mode=='remaining' else []))
            assert len(after)==len(visits) and all(r[1]==scope for r in after)
            assert len(records)==2 and records[1][0]=='quota-after'
            if mode=='remaining':
                assert records[1][1:3]==('committed','completed') and records[1][3]
            else:
                assert records[1][1]=='not_executed' and not records[1][3]
            assert all(j['state']=='succeeded' for j in case.read('agents.list',project='project'))
            assert len(case.read('grants.list',chat='project-agent'))==(2 if mode=='remaining' else 1)
            if not i:
                frozen=after,records,len(case.requests)
            else:
                assert (after,records,len(case.requests))==frozen
    print('PASS two Copilot cold starts, same quota and no duplicate delegation',mode)


def managed(app):
    import threading
    from macos_command_managed import install, PACKAGE, BRANCHES, LEAVES, WRITE, READ
    case=app.case
    configure(case,lambda db,q:q('agents.setLimits',concurrency=2,maxChildren=4,timeoutSeconds=180))
    first, method, prefix=install(case,app.gui.parents[1]/'Resources'/'ExtensionAssets',
                                *(Path(p).resolve(strict=True) for p in sys.argv[8:10]))
    canvas=prefix+'canvas_state'
    user='请用两个受管子任务，分别在测试项目里读取 local.txt 并更新 queued.txt、只查询图像画布状态。各自再请一个纯文本子任务总结。'
    script=WRITE+'; /bin/cat local.txt'
    (case.work/'local.txt').write_text('verified')
    (case.work/'queued.txt').write_text('before')
    entered,proceed=threading.Event(),threading.Event()
    both,ready,nested=[threading.Barrier(2,timeout=t) for t in (15,100,65)]
    receipts,observed,visits,results={},{},[],[]
    def respond(messages,tools):
        task=next(m['content'] for m in reversed(messages) if m['role']=='user').partition('\n\n<dunlin-extension-context>\n')[0]
        last=messages[-1]
        ident=last.get('tool_call_id','')
        print('REQUEST',task,ident,sorted(tools) if not ident else str(last.get('content'))[:285],flush=True)
        if ident:
            assert ident not in receipts
            receipts[ident]=last['content']
        if task==user:
            if not ident:
                assert canvas in tools and 'managed' in tools['delegate_parallel']['parameters']['properties']['tools']['enum']
                (instance,),=case.query('SELECT runtime_instance FROM extension_bindings WHERE enabled=1 AND package=?',PACKAGE)
                assert instance and instance!=first
                observed['instance']=instance
                return tool('pair','delegate_parallel',tasks=BRANCHES,tools='managed')
            assert ident=='pair'
            results.extend(json.loads(last['content']))
            assert len(results)==2 and [r['text'] for r in results]==['完成'+t for t in BRANCHES]
            assert all(v['status']=='completed' and 'effectFailure' not in v for v in results)
            return answer('已核对真实画布、沙箱文件与两份总结。')
        if task in LEAVES:
            assert not tools and task not in visits
            visits.append(task)
            nested.wait()
            entered.set()
            assert proceed.wait(32)
            return answer('总结'+task)
        index=BRANCHES.index(task)
        assert not {'host_exec','ssh_exec','exec','workflow','delegate_parallel'} & tools.keys()
        assert 'shell' in tools and canvas in tools and 'read_file' in tools
        if not ident:
            assert 'delegate_agent' in tools and set(tools['delegate_agent']['parameters']['properties'])=={'task'}
            visits.append(task)
            both.wait()
            return tool('local','shell',command=READ) if not index else tool('canvas',canvas)
        if ident in ('local','canvas'):
            value=json.loads(last['content'])
            if ident=='local':
                assert not index and not value['exit_code'] and value['output']=='verified'
            else:
                assert index and value['isError'] is False and value['value']['connected'] is False
                assert value['value']['digest']==value['content'][0]['text'] and value['value']['nodeCount']==0
            ready.wait()
            if not index:
                return tool('write','shell',command=script)
            deadline=time.monotonic()+70
            while time.monotonic()<deadline:
                stages=(case.state/'workspace-guest/tasks').glob('*/job/stage/queued.txt')
                if any(f.is_file() and f.read_text()=='stage' for f in stages):
                    assert (case.work/'queued.txt').read_text()=='before'
                    observed['submitted']=time.monotonic_ns()
                    print('STAGE',observed['submitted'],'project before, stage stage',flush=True)
                    return tool('later','read_file',path='queued.txt')
                time.sleep(.02)
            raise AssertionError('未观察到签名沙箱暂存写入')
        if ident in ('write','later'):
            if ident=='later':
                value=json.loads(last['content'])
                assert value['text']=='final' and value['sha256']==digest('final')
                observed['read']=time.monotonic_ns()
            else:
                assert '/job/stage' in last['content'] and 'verified' in last['content'] and last['content'].startswith('exit_code=0')
            assert (case.work/'queued.txt').read_text()=='final' and (case.work/'once.txt').read_text()=='one'
            return tool('nested'+str(index),'delegate_agent',task=LEAVES[index])
        assert ident=='nested'+str(index)
        v=json.loads(last['content'])
        assert v['status']=='completed' and v['text']=='总结'+LEAVES[index]
        return answer('完成'+task)
    def resolve(source):
        print('REVIEW MODEL',source,flush=True)
        assert source['user']==user
        return answer('{"decision":"ask","reason":"本项受管操作需要单独核实"}')
    case.respond,case.resolve=respond,resolve
    with app.opened():
        app.expect('plugin.page.'+PACKAGE,limit=60)
        app.send(user)
        try:
            until=time.monotonic()+110
            while not entered.wait(.16) and not case.errors and time.monotonic()<until:
                view=app.run('dump')
                if 'approval.allowOnce' in view:
                    app.review('approval.allowOnce')
                elif 'agents.approval.allow' in view:
                    app.review('agents.approval.allow',agent=True)
                elif 'chat.review.show' in view:
                    app.run('press','chat.review.show',required=False)
                elif 'chat.send' in view and 'chat.stop' not in view:
                    break
            if not entered.is_set():
                app.dump('审批|批准|失败|完成|拒绝|允许|异常|approval|错误')
                raise AssertionError((visits,case.errors))
            view=app.expect('子智能体共 4','#1 等待','#2 等待','#3 运行中','#4 运行中',limit=8)
            print('LIVE',[r for r in view.splitlines() if 'chat.agent.children' in r])
            jobs={j['task']:j for j in case.read('agents.list',project='project')}
            assert [jobs[t]['state'] for t in BRANCHES+LEAVES]==['waiting','waiting','running','running']
            assert not any(h.broken for h in (both,ready,nested))
        finally:
            proceed.set()
        app.finish('已核对真实画布、沙箱文件与两份总结。')
        jobs={j['task']:j for j in case.read('agents.list',project='project')}
        assert all(j['state']=='succeeded' and 'effectFailure' not in j for j in jobs.values())
        rows=case.query('SELECT id,chat,name,stage,outcome,grant_id,call_id,execution_ms FROM tool_records ORDER BY id')
        assert len(rows)==7 and all(r[3:5]==('committed','completed') for r in rows)
        print('TOOLS',rows,flush=True)
        assert 3e9<=observed['read']-observed['submitted']<30e9
        assert next(r for r in rows if r[6]=='later')[7]>2000
        calls=case.query('SELECT c.id,c.package,c.method,c.status,s.chat,s.instance FROM extension_calls c JOIN extension_native_scopes s ON s.call=c.id WHERE c.method=?',method)
        print('PLUGIN',calls)
        assert len(calls)==1 and calls[0][1:]==(PACKAGE,method,'reported',jobs[BRANCHES[1]]['chat'],observed['instance'])
        grants=[]
        records={r[0]:r for r in rows}
        for chat in ['project-agent']+[j['chat'] for j in jobs.values()]:
            grants.extend(case.read('grants.list',chat=chat))
        assert len(grants)==len({g['id'] for g in grants})==5
        for g in grants:
            r=records[g['execution']['recordID']]
            assert g['allowed'] and g['argsHash']==digest(g['arguments']) and r[5]==g['id']
            assert r[1:4]==(g['chat'],g['tool'],g['execution']['stage'])
            print('GRANT',g['id'],g['chat'],g['tool'],g['arguments'],g.get('authorization',{}).get('via'))
        assert json.loads(next(g['arguments'] for g in grants if g['tool']=='shell'))==dict(command=script)
        ext,=[g for g in grants if g['tool']==canvas]
        assert ext['origin']['package']==PACKAGE and ext['origin']['capability']=='canvas_state'
        for i,t in enumerate(LEAVES):
            assert jobs[t]['parent']==jobs[BRANCHES[i]]['id']
            assert json.loads(receipts['nested'+str(i)])['child']==jobs[t]['id']
        assert case.query('SELECT count(*),count(distinct run) FROM agent_ordinary_delegations')==[(4,1)]
        print('PASS signed Copilot managed, real DSH and sandbox, queued reader, nested lease handoff',observed)


def retention(app):
    case = app.case
    path = case.state / 'settings.json'
    cfg = json.loads(path.read_bytes())
    cfg['context'].update(headroomTokens=100)
    path.write_bytes(encode(cfg))

    def details(expected):
        app.run('front')
        assert app.run('press', 'settings.open') == '0'
        app.expect('com_apple_SwiftUI_Settings_window', '上下文压缩')
        assert app.run('press', '上下文压缩') == '0'
        app.expect('context.budget.details', f'预算 25% · {expected}% 原文')
        assert app.run('press', 'context.budget.details') == '0'
        app.expect('context.retention', f'保留最近约 {expected}% 原文')

    with app.opened():
        details(16)
        for n in range(15, 4, -1):
            assert app.run('decrease', 'context.retention') == '0'
            app.expect(f'保留最近约 {n}% 原文')
        app.dump('context.retention|预算 25%')
    saved = json.loads(path.read_bytes())['context']
    assert (saved['retainRatio'], saved['threshold'], saved['headroomTokens']) == (.05, .25, 100), saved
    with app.opened():
        details(5)
        print('PASS retention 16% -> 5%, cold GUI restore, headroom=100')
    snapshots = []

    def respond(messages, tools):
        assert 'context_search' in tools
        snapshots.append(messages)
        return answer('A' + 'r' * 160)
    case.respond = respond
    before = path.read_bytes()
    with case.owner():
        for uid in ('first', 'second'):
            result = case.wait(case.follow(uid, uid + '-unique-' + 'z' * 13900))
            assert result['state'] == 'completed', result['state']
    assert len(snapshots) == 2 and len(case.summaries) == 1
    after = snapshots[1]
    assert not any(str(m.get('content')).startswith('first-unique-') for m in after)
    assert after[-1]['content'].startswith('second-unique-')
    assert sum(str(m.get('content')).startswith('Earlier conversation checkpoint') for m in after) == 1
    assert path.read_bytes() == before
    print('PASS Command consumed Copilot policy, 2 main requests, 1 checkpoint and 1 summary')


if __name__ == '__main__':
    if not __debug__ or sys.platform != 'darwin':
        raise SystemExit('需要 macOS 且必须启用断言')
    binary, library, gui, ax, root, evidence = [Path(p).resolve() for p in sys.argv[1:7]]
    name = sys.argv[7]
    cases = {'retention': retention, 'managed': managed, 'quota': quota, 'limits': limits, 'workflow': workflow, 'crash': crash, 'cancel': crash, 'invalid': invalid, 'hard': hard, 'manual': manual, 'parallel': parallel, 'same': parallel, 'partial': parallel, 'continuity': continuity, 'basic': basic}
    cases.update(expired=quota,remaining=quota)
    single = name=='workflow' and len(sys.argv)==11
    assert name in cases and root.parent.exists() and (single or not root.exists())
    os.environ['DUNLIN_COMMAND_KEEP'] = str(root)
    session = name
    if single:
        from macos_acceptance_project import single_project as project
        session = sys.argv[10]
        assert session.startswith('guest-')
    with project(session, 32768) as current:
        configure(current)
        cases[name](Copilot(current, gui, ax, evidence))
