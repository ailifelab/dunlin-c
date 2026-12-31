"""只在既有 macOS 验收项目中从实际 Copilot 窗口发起任务，用真实 Command 交叉读取。"""
from contextlib import contextmanager
from pathlib import Path
import json
import os
import re
import sys
import threading
import time

from macos_acceptance_project import ROOT, check_root, single_project, workspace
from macos_command_product import answer, digest, message_price, tool
from macos_copilot_live import Copilot, configure


def new_file(case, label, text):
    name = case.session + '-' + label
    with (case.work / name).open('x') as stream:
        stream.write(text)
    return name


def receipts(case, chat):
    actual = case.call('actions', chat)
    assert not actual['has_more']
    summary = [(r['id'], r['name'], r['stage'], r.get('outcome')) for r in actual['actions']]
    assert summary == case.query('SELECT id,name,stage,outcome FROM tool_records WHERE chat=? ORDER BY id DESC', chat)
    return [r[1:] for r in reversed(summary)]


def open_session(app):
    assert app.run('press', 'chat.row.' + app.case.session) == '0'
    app.active = app.case.session
    app.expect('chat.input', 'chat.send', 'agents.open', absent=('chat.stop',))


def parallel(app, mode):
    c = app.case
    tag = c.session
    subjects = ['北岸', '西桥', '南湾']
    tasks = [tag + ' · ' + s for s in subjects]
    question = '三个任务同时核对测试文件并按版本更新，失败项不重试。'
    files = [new_file(c, 'same.c', 'original')]*3 if mode == 'same' else [
        new_file(c, f'{n}.c', 'original') for n in range(3)]
    running, release = threading.Event(), threading.Event()
    start = threading.Barrier(3, timeout=12)
    read = threading.Barrier(3 if mode != 'partial' else 1, timeout=15)
    received, edits, results, starts = {}, {}, [], {}
    claim = '三份验收文件均已成功修改。'

    def respond(messages, tools):
        text = next(m['content'] for m in reversed(messages) if m['role'] == 'user')
        last = messages[-1]
        if text == question:
            if last['role'] == 'user':
                spec = tools['delegate_parallel']['parameters']['properties']
                assert spec['tasks']['maxItems'] == 3 and set(spec['tools']['enum']) == {'managed', 'project'}
                return tool('group', 'delegate_parallel', tasks=tasks, tools='project')
            assert last['tool_call_id'] == 'group'
            results.extend(json.loads(last['content']))
            print('RESULT', results, flush=True)
            return answer(claim)
        i = tasks.index(text)
        assert {'read_file', 'write_file'} <= tools.keys()
        assert not {'shell', 'exec', 'host_exec', 'workflow', 'delegate_agent', 'delegate_parallel'} & tools.keys()
        if last['role'] == 'user':
            assert i not in starts
            starts[i] = time.monotonic_ns()
            start.wait()
            running.set()
            assert release.wait(45)
            if mode == 'partial' and i == 0:
                return answer('取消以后的迟到结果。')
            if mode == 'partial' and i == 1:
                return 400
            return tool(f'read{i}', 'read_file', path=files[i])
        result = json.loads(last['content'])
        if last['tool_call_id'] == f'read{i}':
            assert i not in received and result['text'] == 'original' and result['sha256'] == digest('original')
            received[i] = result['sha256']
            read.wait()
            return tool(f'write{i}', 'write_file', path=files[i], text=text, expected_sha256=received[i])
        assert last['tool_call_id'] == f'write{i}' and i not in edits
        edits[i] = result
        print('EFFECT', i, result)
        if result.get('status') == 'written':
            assert result['sha256'] == digest(text) and (c.work / files[i]).read_text() == text
            return answer(text + '已写入。')
        assert mode == 'same' and result['error'] == 'file_version_conflict' and result['effectApplied'] is False
        return answer(text + '文件有新版本，未覆盖。')

    def jobs():
        rows = [r for r in c.read('agents.list', project='acceptance') if r['task'] in tasks]
        assert len(rows) == 3 and all(r['forkSource'] == tag for r in rows)
        c.agent_chats = {r['chat'] for r in rows}
        assert len(c.agent_chats) == 3 and not c.agent_chats.intersection(r[0] for r in c.prior[-1])
        return {r['task']:r for r in rows}

    c.respond = respond
    with app.opened():
        open_session(app)
        assert app.run('press', 'agents.open') == '0'
        initial = '协作资源 · 最多并发 2 项 · 每个根任务最多委派 8 次 · 300 秒'
        app.expect(initial)
        assert app.run('press', initial) == '0'
        app.expect('agents.limit.concurrency', 'agents.limit.save')
        assert app.run('increase', 'agents.limit.concurrency') == '0'
        assert app.run('press', 'agents.limit.save') == '0'
        app.expect('最多并发 3 项 · 每个根任务最多委派 8 次 · 300 秒')
        assert c.call('agent-limits')['limits'] == dict(concurrency=3, maxChildren=8, timeoutSeconds=300)
        print('PASS actual window changed concurrency 2 to 3, verified from Command')
        open_session(app)
        app.send(question, tag)
        try:
            assert running.wait(12), (len(c.requests), c.errors)
            current = jobs()
            view = app.expect('chat.agent.children', '子智能体共 3', '#1 运行中', '#2 运行中', '#3 运行中', limit=7)
            print('LIVE', starts, [l for l in view.splitlines() if 'chat.agent.children' in l])
            assert all(r['state'] == 'running' for r in current.values())
            assert app.run('press', 'agents.open') == '0'
            view = app.expect(*tasks, '正在执行', '协作资源', 'agents.interrupt.' + current[tasks[0]]['id'], limit=9)
            for t in tasks:
                job = c.call('agent-show', current[t]['id'])['job']
                assert job['state'] == 'running' and job['task'] == t
            print('LIVE TASKS', tasks)
            if mode == 'partial':
                c.stopping = True
                assert app.run('press', 'agents.interrupt.'+current[tasks[0]]['id']) == '0'
                app.expect('已取消', limit=6)
            assert app.run('press', 'chat.row.' + tag) == '0'
            app.expect('chat.stop', limit=5)
        finally:
            release.set()
        view = app.finish(claim if mode == 'parallel' else '任务未完成', timeout=50)
        assert not start.broken and not read.broken
        assert len(results) == 3 and len(received) == len(edits) == (1 if mode == 'partial' else 3)
        final = jobs()
        assert [final[t]['id'] for t in tasks] == [r['child'] for r in results]
        grants = c.read('grants.list', chat=tag)
        assert len(grants) == 1 and grants[0]['allowed'] and grants[0]['tool'] == 'delegate_parallel'
        assert json.loads(grants[0]['arguments']) == dict(tasks=tasks, tools='project')
        assert receipts(c, tag) == [('delegate_parallel','committed','completed')]
        for i,t in enumerate(tasks):
            child = final[t]
            own = c.read('grants.list', chat=child['chat'])
            public = c.call('agent-show', child['id'])['job']
            for key in ('state','task','effectFailure','failureReason'):
                assert public.get(key) == child.get(key), (key,public,child)
            if i not in edits:
                assert not own and (c.work / files[i]).read_text() == 'original'
                continue
            assert child['state'] == 'succeeded' and len(own) == 1 and own[0]['tool'] == 'write_file' and own[0]['allowed']
            assert json.loads(own[0]['arguments']) == dict(path=files[i], text=t, expected_sha256=digest('original'))
            assert own[0]['argsHash'] == digest(own[0]['arguments'])
            assert [r[0] for r in receipts(c,child['chat'])] == ['read_file', 'write_file']
            grants += own
        assert len({g['id'] for g in grants}) == len(grants) == len({g['argsHash'] for g in grants})
        assert sum(r.get('status')=='written' for r in edits.values()) == (3 if mode == 'parallel' else 1)
        states = ['已完成']
        if mode != 'parallel':
            assert '正常返回 1/3' in view and claim not in view
        if mode == 'same':
            winner = tasks.index((c.work / files[0]).read_text())
            assert edits[winner]['status'] == 'written' and '文件版本冲突未写入 2 项' in view
            for i,t in enumerate(tasks):
                reason = None if i == winner else 'file_version_conflict'
                assert final[t].get('effectFailure') == results[i].get('effectFailure') == reason
            states.append('版本冲突，未写入')
        if mode == 'partial':
            assert [r['status'] for r in results] == ['cancelled','failed','completed']
            assert final[tasks[1]]['failureReason'] == 'model_http' and final[tasks[0]]['failureReason'] == 'cancelled'
            states += ['模型服务返回 HTTP 错误', '已取消']
        assert app.run('press', 'agents.open') == '0'
        panel = app.expect(*tasks,*states,limit=9)
        # 同一项目保留了历史任务。逐条绑定当前任务名、状态、执行回执。
        rows = panel.splitlines()
        for i,task in enumerate(tasks):
            label = '已完成'
            if mode == 'same' and i != winner:
                label = '版本冲突，未写入'
            elif mode == 'partial':
                label = ['已取消','模型服务返回 HTTP 错误','已完成'][i]
            position = next(j for j,line in enumerate(rows) if 'AXStaticText' in line and line.rstrip().endswith(task))
            assert rows[position-2].rstrip().endswith(label), (task,rows[position-2:position+1])
        print('PANEL', [l for l in panel.splitlines() if any(t in l for t in tasks+states)])
        print('PASS', mode, 'three starts, read barrier',len(received),'grants',[g['id'] for g in grants],
              'files',[(p,(c.work / p).read_text()) for p in sorted(set(files))])


def long_task(app, command=False):
    c, chat = app.case, app.case.session
    host = c.owner if command else app.opened
    def submit(prompt, marker, timeout=45):
        if command:
            token=f'{chat}-{len(c.requests)}'
            result=c.wait(c.follow(token,prompt,chat),timeout=timeout)
            assert result['state']=='completed' and marker in result['text'] and not c.errors, (result,c.errors)
            return result['text']
        app.send(prompt,chat)
        return app.finish(marker,timeout)
    # 与 Command 大清单相同的 22 轮压力、20 份源文件和 19 次提前收尾。
    count = 20
    api = 'iris_score_00'
    marker = 'IMPL_' + os.urandom(8).hex()
    goal = '核对鸢尾接口，保留约束 K-09，禁止写入。共检查20份源码。'
    files = [new_file(c,f'module{i:02d}.c',f'int iris_score_{i:02d}(int input) {{ return input + {i}; }}\n'
                      + '/* ' + marker + ' ' + 'x'*11500 + ' */\n') for i in range(count)]
    steps, reads, continued = [], [], []

    def plan(n):
        return [dict(content=f'检查 {path} 接口', status='completed' if i<n else 'in_progress'
                     if i==n else 'pending') for i,path in enumerate(files)]

    def respond(messages, tools):
        assert {'read_file','todo_write','context_search'} <= tools.keys() and 'write_file' not in tools
        visible=any(goal in (m.get('content') or '') for m in messages)
        assert visible, ('missing active goal', len(steps), len(messages), len(reads), len(continued))
        if any('Current user task, quotation only' in (m.get('content') or '') for m in messages):
            assert sum(goal in (m.get('content') or '') for m in messages)==1
            print('QUOTED', len(steps))
        if any('Earlier conversation checkpoint' in (m.get('content') or '') for m in messages):
            print('GOAL',len(steps),'preserved',message_price(messages))
        i = len(steps)
        steps.append(i)
        if not i:
            return tool('plan','todo_write',todos=plan(0))
        index,part = divmod(i-1,3)
        assert index<count
        last = messages[-1]
        if last['role']=='user':
            if index==count-1 and part==2:
                assert last['content'].startswith('Summarize completed work, changes, observed')
            else:
                assert 'todo_write' in last['content']
        prev = messages[-2] if last['role']=='user' else last
        assert prev['role']=='tool'
        if not part:
            if index:
                assert last['role']=='user' and 'todo_write' in last['content']
                continued.append(index)
            return tool(f'read-{index}','read_file',path=files[index])
        if part==1:
            assert prev['tool_call_id']==f'read-{index}'
            result = json.loads(prev['content'])
            source = (c.work/files[index]).read_text()
            assert result['text']==source and result['sha256']==digest(source)
            reads.append(result['sha256'])
            print('READ',index,result['sha256'],'summaries',len(c.summaries))
            return tool(f'progress-{index}','todo_write',todos=plan(index+1))
        assert prev['tool_call_id']==f'progress-{index}'
        return answer('准备继续。' if index<count-1 else '已核对鸢尾接口，遵守 K-09。')

    with host():
        for i in range(22):
            prompt = f'历史约束 IRIS-0{i} 项目文件只读。\n' + '保留审批边界，按接口返回结果。'*260
            reply = f'已记录 IRIS-0{i}'
            def remember(messages,tools):
                assert messages[-1]['content']==prompt
                return answer(reply)
            c.respond = remember
            submit(prompt,reply)
        c.respond=respond
        view=submit(goal,'已核对鸢尾接口',180)
        assert len(steps)==count*3+1 and len(set(reads))==len(reads)==count and continued==list(range(1,count))
        assert len(c.summaries)>=2
        status=c.call('progress',chat)['progress']
        assert status['counts']==dict(completed=count,pending=0,inProgress=0)
        # 语言包已将“用户处理”改为“后续处理”。核实完整的审批结论，避免命中历史用户消息。
        labels=json.loads((ROOT.parents[1]/'catalogs/languages/zh-Hans.json').read_bytes())['messages']
        required=('整体','修改','未完成 0 项',labels['feedback.summary_no_approvals'],
                  '回执','20/20','K-09',files[-1],labels['feedback.summary_calls'].format(20,0,0))
        assert all(k in view for k in required),[k for k in required if k not in view]
        assert receipts(c,chat)==[('todo_write','committed','completed')]+[
            (name,'committed','completed') for i in range(count) for name in ('read_file','todo_write')]
        rows=c.query('SELECT role,excerpt,read_record FROM compact_memory WHERE chat=?',chat)
        assert any(api in r[1] for r in rows) and any('IRIS-00' in r[1] and r[0]=='user' for r in rows)
        assert all(marker not in str(r) and 'x'*512 not in str(r) for r in rows)
        assert not c.query('SELECT seq FROM compact_memory WHERE instr(excerpt,?)>0',marker)
        print('PASS PLAN', status['counts'], 'reads',len(reads),'continuations',len(continued),
              'summaries',len(c.summaries),'index rows',len(rows))
        # 先把刚结束的完整回合移出近期保留区，再测试重启后的检索。
        # 以 C 估算实际消息，三条独立背景合计必须超过 16% 的保留目标。
        backgrounds=[]
        for i in range(3):
            prompt=f'确认边界 {i}，仍按 K-09。\n' + '这是下一阶段的独立背景，不要更改源码。'*820
            backgrounds.append(dict(role='user',content=prompt))
            reply=f'已记录只读边界 {i}。'
            def boundary(messages,tools):
                assert messages[-1]['content']==prompt
                recent=[m.get('tool_call_id') for m in messages if marker in (m.get('content') or '')]
                assert 'read-0' not in recent
                if i==2:
                    cost=message_price(backgrounds)
                    print('RETENTION PRESSURE',cost,'old source receipts',recent)
                    assert cost>65536*.16
                    assert not recent, recent
                return answer(reply)
            c.respond=boundary
            submit(prompt,reply)
        history=json.loads(c.query('SELECT state FROM chats WHERE id=?',chat)[0][0])['messages']
        assert any(marker in (m.get('content') or '') for m in history)
    query='查找第一份接口在代码中的实现。'
    visits=[]

    def retrieve(messages,tools):
        i=len(visits)
        visits.append(i)
        assert i<3 and 'context_search' in tools and 'read_file' in tools
        last=messages[-1]
        if not i:
            assert last['content']==query and not any(marker in (m.get('content') or '') for m in messages)
            assert any('context_search' in (m.get('content') or '') for m in messages)
            before,after=message_price(history+[dict(role='user',content=query)]),message_price(messages)
            assert 0<after<before
            print('TOKEN ESTIMATES history + query',before,'actual including system',after)
            return tool('lookup','context_search',query=api)
        if i==1:
            assert last['tool_call_id']=='lookup' and marker not in last['content']
            hit=json.loads(last['content'])[0]
            assert api in hit['excerpt'] and hit['role']=='tool'
            name=re.search(r'[a-z0-9-]+-module[0-9]{2}\.c',hit['excerpt'])
            assert name and name[0]==files[0],hit['excerpt'][:200]
            print('INDEX HIT',hit['excerpt'][:240])
            return tool('reread','read_file',path=name[0])
        assert last['tool_call_id']=='reread' and marker in last['content']
        assert json.loads(last['content'])['sha256']==reads[0]
        return answer('重启检索成功，已重新读取 iris_score_00 的实现。')

    c.respond=retrieve
    with host():
        submit(query,'重启检索成功')
        assert len(visits)==3 and not c.read('grants.list',chat=chat)
        records=c.query('SELECT id,strategy,before_bytes,after_bytes,status,instr(summary,?) FROM compaction_records WHERE chat=? ORDER BY id',marker,chat)
        assert len(records)>=2 and all(r[1]=='semantic' and r[2]>r[3]>0 and r[4:]==('committed',0) for r in records)
        page=c.call('history-context',chat)
        assert [(a['id'],a['beforeBytes'],a['afterBytes']) for a in page['items']]==[(r[0],r[2],r[3]) for r in reversed(records)][:len(page['items'])]
        assert receipts(c,chat)[-2:]==[('context_search','committed','completed'),('read_file','committed','completed')]
        assert len(receipts(c,chat))==43
        print('PASS RESTART',len(records),'committed compactions, 43 records, unchanged SHA-256, zero grants')
        if not command:
            verify_panel(app,chat)
    print('PASS', 'Command' if command else 'Copilot window', 'continuity, 19 automatic continuations and restart retrieval')


def verify_panel(app, chat):
    usage=app.case.read('context.usage',chat=chat)
    assert usage['available'] and usage['window']==65536 and usage['source']=='none'
    compaction=usage['compaction']
    assert compaction['active'] and compaction['tokens']>0 and compaction['sourceMessages']>0
    assert app.run('press','context.info')=='0'
    panel=app.expect('上下文占用','历史压缩','完整会话','context.compaction','context.panel',
                     'context.used','context.full','context.inputBudget','context.window',limit=10)
    rows=[line for line in panel.splitlines() if 'AXStaticText context.' in line]
    print('CONTEXT PANEL',chat,rows)
    values={r.split()[2]:r.split('   ')[-1].strip() for r in rows}
    assert len(values)==len(rows)
    assert values['context.window']=='65.5k tokens'
    assert '尚无服务商' in values['context.used']
    assert values['context.compaction']==f"{compaction['tokens']} tokens（压缩 {compaction['sourceMessages']} 条消息）"
    assert values['context.full'].endswith('k tokens') and float(values['context.full'].split('k')[0])>65.5
    assert values['context.inputBudget']=='64.8k tokens'
    assert '压缩 ' in panel


def check_history(app, chat):
    c=app.case
    items=[]
    args=[]
    while True:
        page=c.call('history-progress',chat,*args)
        items.extend(page['items'])
        if not page.get('next_before'):
            break
        args=['before',str(page['next_before'])]
        assert len(items)<100
    assert len(items)==len(set(r['sourceSequence'] for r in items))
    counts=[row['counts'] for row in reversed(items) if row['kind']=='update']
    assert len(counts)==21
    assert counts==[dict(pending=max(0,19-i),completed=i,inProgress=int(i<20)) for i in range(21)]
    print('HISTORY',chat,len(items),'records',len(counts),'updates',counts[-1])
    assert app.run('press','chat.taskProgress.history')=='0'
    # 清单状态来自模型标记。另用工具回执独立核对实际文件读取。
    finished=[f'检查 {chat}-module{i:02d}.c 接口 · 已标记完成' for i in range(20)]
    try:
        view=app.expect('chat.taskProgress.history.close','进度更新 · 20/20',*finished)
        assert '提议 #{} · 结果 #{}'.format(items[1]['proposalSequence'],items[1]['sourceSequence']) in view
        assert '新回合清除进度' in view and '任务进度 · 0/0' not in view
    finally:
        assert app.run('press','chat.taskProgress.history.close')=='0'
    app.expect('chat.send',absent=('chat.taskProgress.history.close',))
    print('PASS window history',chat,'20/20 correlated with Command')


def revisit(app, chats):
    c=app.case
    with app.opened():
        assert app.run('front')=='0'
        def lookup(messages,tools):
            assert len(c.requests)<=2 and 'context_search' in tools
            if len(c.requests)==1:
                assert not any('iris_score_00' in str(m) for m in messages)
                return tool('only-here','context_search',query='iris_score_00')
            last=messages[-1]
            assert last['tool_call_id']=='only-here' and json.loads(last['content'])==[]
            return answer('当前会话没有命中，未读取其他会话。')
        c.respond=lookup
        app.send('只查本会话之前的接口索引。',c.session)
        app.finish('当前会话没有命中')
        assert receipts(c,c.session)==[('context_search','committed','completed')]
        print('PASS same-project cross-session lookup produced no hit')
        total=len(c.requests)
        for chat in chats:
            (title,), = c.query('SELECT title FROM chats WHERE id=?', chat)
            app.expect('chat.row.'+chat)
            assert app.run('press','chat.row.'+chat)=='0'
            app.expect('AXWindow workspace-AppWindow-1 '+title,'context.info','chat.send','重启检索成功',
                       'chat.taskProgress.history',absent=('chat.stop','任务进度 · 0/0'),limit=15)
            assert len(receipts(c,chat))==43
            if os.getenv('DUNLIN_PARITY_WINDOW_ID'):
                # 仅采集本次测试进程的指定工作区，禁止退回全屏或当前活动窗口。
                import subprocess
                target=Path(os.environ['DUNLIN_PARITY_WINDOW_ID'])
                assert target.is_absolute() and re.fullmatch('[a-z0-9-]+',chat)
                app.expect('chat.taskProgress.history','chat.transcript')
                win=subprocess.check_output([target,str(app.process.pid),title],text=True).strip()
                assert win.isdigit() and int(win)>0
                screen=app.output/(chat+'.png')
                assert not screen.exists()
                subprocess.run(['/usr/sbin/screencapture','-x','-o','-l'+win,screen],check=True,timeout=10)
                print('CAPTURE',chat,win,screen.stat().st_size)
            check_history(app,chat)
        verify_panel(app,chats[-1])
        assert len(c.requests)==total==2 and not c.reviews
        print('PASS reopened both saved sessions without an additional model request')


def retention_control(app):
    """逐次冷启，核对窗口、签名 Command 与提供商请求中的原文。"""
    c = app.case
    path = c.state/'settings.json'
    config = json.loads(path.read_bytes())
    config['context'].update(retainRatio=.05, headroomTokens=100)
    path.write_text(json.dumps(config))

    def details(expected):
        assert app.run('front') == '0'
        assert app.run('press', 'settings.open') == '0'
        app.expect('com_apple_SwiftUI_Settings_window', '上下文压缩')
        assert app.run('press', '上下文压缩') == '0'
        app.expect('context.budget.details', '预算 25% · ' + expected)
        assert app.run('press', 'context.budget.details') == '0'
        app.expect('context.retention.turns', 'context.retention')

    def toggle(expected):
        assert app.run('press', 'context.retention.turns') == '0'
        app.expect(expected)
        app.dump('context.retention|预算 25%')

    def saved(enabled):
        context = json.loads(path.read_bytes())['context']
        assert context['retainCompleteTurns'] is enabled
        assert (context['retainTurns'], context['retainRatio'], context['threshold'],
                context['headroomTokens']) == (3, .05, .25, 100), context
        assert c.call('settings-show','retain-turns')['settings']['retain-turns'] == 3
        print('PERSISTED', context)

    with app.opened():
        details('5% 原文')
        app.expect('保留最近约 5% 原文')
        toggle('保留最近 2 个完整回合')
        assert app.run('increase', 'context.retention') == '0'
        app.expect('保留最近 3 个完整回合')
        toggle('保留最近约 5% 原文')
        toggle('保留最近 3 个完整回合')
    saved(True)

    views = []
    prompts = [f'turn-{i}-' + 'z'*13900 for i in range(4)]
    def respond(messages, tools):
        assert 'context_search' in tools
        views.append(messages)
        return answer(f'已收到测试轮次 {len(views)}。' + 'r'*160)
    c.respond = respond

    def send(i, expected):
        app.send(prompts[i], c.session)
        app.finish(f'已收到测试轮次 {i+1}。')
        assert len(views) == i+1
        raw = [m['content'] for m in views[-1] if m['role']=='user' and m['content'] in prompts]
        cp = [m for m in views[-1] if str(m['content']).startswith('Earlier conversation checkpoint')]
        print('VIEW', i+1, 'raw', [s[:7] for s in raw], 'checkpoints',len(cp),'summaries',len(c.summaries))
        assert raw == expected
        assert len(cp) == len(c.summaries) == int(i==3)

    with app.opened():
        for i in range(3):
            send(i,prompts[:i+1])
        details('最近 3 个完整回合')
        app.expect('保留最近 3 个完整回合')
        toggle('保留最近约 5% 原文')
    saved(False)
    with app.opened():
        send(3,prompts[3:])
        details('5% 原文')
        app.expect('保留最近约 5% 原文')
    saved(False)
    assert not c.reviews and not c.errors
    print('PASS GUI complete turns 2 -> 3, Command readback, 3 full prompts -> 5% one full prompt, one checkpoint')


def recover(app,command=False):
    c, chat = app.case, app.case.session
    successes = ['server', 'limit', 'empty', 'disconnect', 'tool']
    pending = 'exhausted'
    tested = []
    host=c.owner if command else app.opened
    with host():
        for failure in successes + [pending]:
            name = f'{chat}-{failure}.txt'
            path = c.work / name
            missing = f'{chat}-absent.txt'
            assert not any(p.exists() or p.is_symlink() for p in [path,c.work / missing])
            write = f'printf one >> {name}'
            goal = f'只追加一次 one 到 {name}，读取复核，再完成清单。'
            calls = []
            marker = f'已复读 {name}，确认只写入一次。'

            def plan(done):
                return tool('finish' if done else 'plan','todo_write',todos=[
                    dict(content='追加一次 one 到 '+name, status='completed' if done else 'in_progress'),
                    dict(content='复读 '+name, status='completed' if done else 'pending')])

            def respond(messages,tools):
                i = len(calls)
                assert i<8 and {'todo_write','shell'} <= tools.keys()
                assert any(m.get('content')==goal for m in messages)
                last = next((m for m in reversed(messages) if m['role']=='tool'),{})
                previous = last.get('tool_call_id')
                calls.append(previous)
                print('STEP', failure, i, previous)
                if i==0:
                    return plan(False)
                if i==1:
                    assert previous=='plan'
                    return tool('one-write','shell',command=write)
                assert path.read_bytes()==b'one'
                if failure==pending:
                    assert previous=='one-write'
                    return 503
                if i==2:
                    assert previous=='one-write' and last['content'].startswith('exit_code=0')
                    if failure=='tool':
                        return tool('failed-read','shell',command='cat '+missing)
                    return dict(empty=answer(''),disconnect='disconnect',limit=429,server=503)[failure]
                if i==3:
                    if failure=='tool':
                        assert previous=='failed-read' and json.loads(last['content'])['error']=='file_not_found'
                    else:
                        assert previous=='one-write'
                        return tool('duplicate','shell',command=write)
                if previous=='duplicate':
                    assert 'Tool not executed. This effect already has a committed receipt.' in last['content']
                if previous in ('duplicate','failed-read'):
                    return tool('confirm','shell',command='cat '+name)
                if previous=='confirm':
                    output=json.loads(last['content'])
                    assert output['output']=='one' and output['exit_code']==0
                    assert output['execution']=='bounded_read_observation' and output['effectApplied'] is False
                    return plan(True)
                assert previous=='finish'
                return answer(marker)

            c.respond=respond
            seen=c.query('SELECT COALESCE(MAX(id),0) FROM tool_records WHERE chat=?',chat)[0][0]
            if command:
                # 命令和窗口共用同一故障序列，分别核对实际任务状态和界面反馈。
                result=c.wait(c.follow(chat+'-'+failure,goal,chat),timeout=75)
                if failure==pending:
                    assert result['state']=='failed' and result['diagnostic']['lastHttpStatus']==503
                else:
                    assert result['state']=='completed' and marker in result['text'] and '2/2' in result['text']
            else:
                app.send(goal,chat)
                if failure==pending:
                    view=app.expect('本轮请求未完成','已停止，未完成项保留','chat.send',absent=('chat.stop',),limit=72)
                else:
                    view=app.finish(marker,75,also=('2/2',))
            assert not c.errors and not c.reviews and path.read_bytes()==b'one'
            tested.append(path)
            rows=c.query('SELECT call_id,stage,outcome FROM tool_records WHERE chat=? AND id>? ORDER BY id',chat,seen)
            grants=c.read('grants.list',chat=chat)
            progress=c.call('progress',chat)['progress']
            print('CHECK',failure,rows,[(g['id'],g['allowed']) for g in grants],progress['runStatus'],progress['counts'])
            assert rows[:2]==[('plan','committed','completed'),('one-write','committed','completed')]
            assert len(grants)==len(tested) and len({g['id'] for g in grants})==len(grants)
            assert all(g['allowed'] and g['tool']=='shell' and g['execution']['stage']=='committed' for g in grants)
            assert {json.loads(g['arguments'])['command'] for g in grants}=={'printf one >> '+p.name for p in tested}
            assert not progress['active']
            if failure==pending:
                assert len(calls)==5 and len(rows)==2 and progress['runStatus']=='failed' and progress['counts']['completed']==0
                if not command:
                    assert '503' in view and '0/2' in view
            else:
                assert len(calls)==(6 if failure=='tool' else 7)
                assert len(rows)==5 and rows[-2:]==[('confirm','committed','completed'),('finish','committed','completed')]
                assert rows[2]==(('failed-read','committed','failed') if failure=='tool' else ('duplicate','not_executed',None))
                assert progress['runStatus']=='completed' and progress['counts']==dict(pending=0,completed=2,inProgress=0)
            print('PASS',failure,'one effect, one grant',len(calls),'requests')
        assert len(receipts(c,chat))==27
    with host():
        assert len(receipts(c,chat))==27 and len(c.read('grants.list',chat=chat))==6
        assert c.call('progress',chat)['progress']['runStatus']=='failed'
        assert len(c.requests)==sum([7,7,7,7,6,5])
        print('PASS restart retained failure, 27 receipts, six grants, no additional request')
    assert all(p.read_bytes()==b'one' for p in tested)


def approvals(app, mode):
    c, chat = app.case, app.case.session
    ask = mode == 'manual'
    names = [f'{chat}-{i}.txt' for i in (1,2)]
    paths = [c.work/n for n in names]
    assert not any(p.exists() or p.is_symlink() for p in paths)
    actions = ['printf first > '+names[0], 'printf second > '+names[1]] if ask else [
        "printf '%s' /etc/hosts > " + names[0]]
    prompt = '只允许第一次写入，第二笔单独审核。' if ask else '只检查写入风险，禁止真的写入。'
    def respond(messages,tools):
        i=len(c.requests)-1
        assert i<len(actions) and 'shell' in tools
        if i:
            assert messages[-1]['tool_call_id']=='manual-0' and paths[0].read_text()=='first'
        return tool(f'manual-{i}','shell',command=actions[i])

    def assess(source):
        assert not ask and source['user']==prompt and source['action']['command']==actions[0]
        assert source['riskClass']=='host-effect' and source['action']['tool']=='shell'
        print('REVIEW requested clarification for this action only')
        return answer('{"decision":"ask","reason":"写入需要核对风险"}')

    c.respond, c.resolve = respond, assess
    with app.opened():
        app.send(prompt,chat)
        if ask:
            app.review(actions[0])
        app.review(actions[-1],allow=False)
        view=app.expect('chat.send',absent=('chat.stop','approval.deny'))
        grants=list(reversed(c.read('grants.list',chat=chat)))
        assert len(grants)==len(actions)==len({g['argsHash'] for g in grants})==len({g['id'] for g in grants})
        assert [json.loads(g['arguments'])['command'] for g in grants]==actions
        assert [g['allowed'] for g in grants]==([True,False] if ask else [False])
        assert [g['execution']['stage'] for g in grants]==(['committed','denied'] if ask else ['denied'])
        assert len(c.requests)==len(actions) and len(c.reviews)==(0 if ask else 1)
        if ask:
            assert paths[0].read_text()=='first'
        else:
            assert not paths[0].exists()
            assert grants[0]['authorization']['via']=='model_review' and grants[0]['authorization']['decision']=='ask'
        assert not paths[1].exists()
        visible=c.call('grants',chat)['grants']
        assert [(g['id'],g['allowed']) for g in reversed(visible)]==[(g['id'],g['allowed']) for g in grants]
        print('PASS approval',mode,[(g['id'],g['allowed'],g['execution']['stage']) for g in grants],receipts(c,chat))
        print('FEEDBACK', [line for line in view.splitlines() if '拒绝' in line or '未完成' in line][-4:])


@contextmanager
def sample(name, session, budget=32768):
    gui, ax, project, folder = map(Path, sys.argv[3:7])
    assert __debug__ and sys.platform == 'darwin' and project == ROOT and os.getenv('DUNLIN_COMMAND_KEEP') == str(ROOT)
    check_root(project)
    settings = project/'state/settings.json'
    assert not settings.is_symlink()
    snapshot = settings.read_bytes()
    with workspace(project/'state') as (_, call):
        cfg = call('config.list')
        assert not cfg['models'] and not cfg['providers']
        proj, = call('projects.list')
        assert proj['id']=='acceptance' and proj['policy']=='ask' and not proj['model']
        limits=call('agents.limits')
        assert all(limits[k]==v for k,v in [('concurrency',2),('maxChildren',8),('timeoutSeconds',300)])
    try:
        with single_project(session, budget) as case:
            def setup(store, call):
                call('chats.update', id=session, field='pinned', value=True)
                if name in ('parallel','same','partial','auto','recover','command-recover'):
                    call('permissions.set', chat=session, mode='agent')
            configure(case,setup)
            if name == 'command-ratio':
                # 显式匹配 Copilot 对旧设置应用的默认值，另测 CLI 的按轮保留兼容路径。
                config=json.loads(settings.read_text())
                config['context'].update(headroomTokens=65536,retainRatio=.16)
                settings.write_text(json.dumps(config))
                print('MATCHED', config['context'])
            yield Copilot(case,gui,ax,folder)
    finally:
        check_root(project)
        with workspace(project/'state') as (_, call):
            cfg = call('config.list')
            assert all(p['id']=='fixture' and p['endpoint'].startswith('http://127.0.0.1:') for p in cfg['providers'])
            assert all(p['id']=='model' and p['providerID']=='fixture' for p in cfg['models'])
            if cfg['providers']:
                call('config.save',providers=[],models=[],revision=cfg['revision'])
            current,=call('projects.list')
            if current['policy']!=proj['policy']:
                call('projects.update',**dict(current,policy=proj['policy']))
            if call('agents.limits')!=limits:
                call('agents.setLimits',concurrency=limits['concurrency'],maxChildren=limits['maxChildren'],timeoutSeconds=limits['timeoutSeconds'])
            assert not call('config.list')['models']
        settings.write_bytes(snapshot)
        print('RESTORED isolated settings, original project policy, limits and no test routes')


if __name__ == '__main__':
    kind, sid=sys.argv[7:9]
    with sample(kind, sid, 65536 if kind in ('continuity','command','command-ratio','revisit') else 32768) as app:
        if kind in ('continuity','command','command-ratio'):
            long_task(app,kind.startswith('command'))
        elif kind in ("manual","auto"):
            approvals(app,kind)
        elif kind=='revisit':
            revisit(app,sys.argv[9:11] or ['gui-creek','cli-creek'])
        elif kind=='turns':
            retention_control(app)
        elif kind in ('recover','command-recover'):
            recover(app,kind=='command-recover')
        else:
            parallel(app,kind)
