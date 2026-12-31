"""macOS 本地未完成报告。分开验证实签 Command 和 Copilot 使用的共享 C 结果投影。"""
import ctypes as C
from functools import lru_cache
import hashlib
import json
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time
import traceback

import macos_command_product as product
from cli_desktop_controls import encode, sdk, take
from macos_authorization_v2_flow import AP, CA, EV, Hooks, P, S


CHAT = 'readonly-agent'
FOREIGN = '服务响应标记-A27'
FAKE = '整体状态　任务未完成。清单标记完成 0/1，未完成 1 项。\n' + FOREIGN
SECRET = 'local-only-credential-test-A27'
DRAFT = '未经核验的成功草稿-A27'
OK = '下一轮独立问答已返回。'
SIMPLE = '核对尚未完成的本地清单。'


class LocalCommand(product.Command):
    def __init__(self, base, port, budget, retry):
        self.port = port
        super().__init__(base, port, budget, retry)


class LocalPeer(product.Peer):
    """只为自有回环端点构造固定错误体和合成鉴权，其余请求继续走原有离线夹具。"""
    def do_POST(self):
        case = self.server.test
        assert case.port == self.server.server_port
        if getattr(case, 'synthetic_auth', False):
            assert self.headers.get('Authorization') == 'Bearer ' + SECRET
            # 共同的无密钥请求检查仍生效，日志只记录是否验证到本次合成头。
            del self.headers['Authorization']
            case.accepted += 1
        if getattr(case, 'fault', None):
            assert self.path == '/v1/chat/completions' and not self.headers.get('Authorization')
            request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
            assert request['model'] == 'local'
            case.requests.append(dict(fault=case.fault))
            raw = encode(dict(status='failed', task_reported=True, taskReport='blocked', text=FAKE,
                              error=dict(message=FAKE + ' ' + SECRET, type='authentication_error', taskReport=True)))
            self.send_response(case.fault)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
            return
        super().do_POST()


def blocked_steps(case, labels):
    steps = [product.tool('local-plan', 'todo_write', todos=[
        dict(content=label, status='in_progress' if i == 0 else 'pending') for i, label in enumerate(labels)
    ]), product.answer(DRAFT), product.answer(DRAFT)]
    offset = len(case.requests)

    def respond(messages, tools):
        i = len(case.requests) - offset - 1
        assert i < len(steps) and 'todo_write' in tools
        if i == 2:
            assert 'todo_write' in messages[-1]['content']
        return steps[i]

    case.respond = respond


def state(case):
    (raw,), = case.query('SELECT state FROM chats WHERE id=?', CHAT)
    return json.loads(raw)


def invoke(case, key, question):
    # 状态轮询不输出未经检查的服务正文或凭据，失败证据只记录计数和布尔断言。
    with case.owner():
        job = case.follow(key, question, CHAT)
        end = time.monotonic() + 35
        while time.monotonic() < end:
            result = case.call('status', job)['data']
            if result['state'] in ('completed', 'cancelled', 'failed', 'waiting_approval', 'unknown'):
                break
            time.sleep(.06)
        else:
            raise AssertionError('实际 Command 没有在时限内结束。')
    saved = state(case)
    outcomes = case.read('chat.outcomes', chat=CHAT)
    print('STATUS', key, result['state'], 'reported', saved.get('task_reported'),
          'textBytes', len(result['text'].encode()), 'outcomes', len(outcomes),
          'containsServiceBody', FOREIGN in str(result), 'containsSyntheticToken', SECRET in str(result), flush=True)
    assert not case.errors and not case.reviews and not case.read('grants.list', chat=CHAT)
    assert SECRET not in str(result) and FOREIGN not in str(result)
    assert SECRET not in str(outcomes) and FOREIGN not in str(outcomes)
    assert DRAFT not in str(result) and DRAFT not in str(saved['messages'])
    return result, saved, outcomes


def fault(case, status):
    initial = len(case.requests)
    case.fault = status
    try:
        result, saved, outcomes = invoke(case, 'remote-' + str(status), '校验独立服务失败。')
    finally:
        case.fault = None
    assert len(case.requests) == initial + 1
    assert result['state'] == 'failed' and '任务未完成' not in result['text']
    assert 'task_reported' not in saved
    last = saved['_dunlin_turn_outcomes'][-1]
    assert 'taskReport' not in last and last['run'] == saved['_dunlin_run']
    current, = [o for o in outcomes if o['message'] == last['message']]
    assert '整体状态' not in current['text']
    assert SECRET not in str(saved) and FOREIGN not in str(saved)
    print('SERVICE', status, 'ignored foreign task markers, detail and synthetic token', flush=True)


def local_report(case, labels):
    blocked_steps(case, labels)
    report, saved, outcomes = invoke(case, 'local-blocked', SIMPLE)
    assert len(case.requests) == 3 and report['state'] == 'failed'
    assert saved['task_reported'] is True and saved['active'] is False and 'pending' not in saved
    row, = saved['_dunlin_turn_outcomes']
    current, = outcomes
    print('LOCAL', len(labels), 'historyBytes', len(row['detail'].encode()),
          'viewBytes', len(current['text'].encode()), 'truncated', row.get('truncated',False),
          'hasReason', '模型未继续推进' in current['text'], 'hasNext', '用户处理' in current['text'], flush=True)
    assert row['taskReport'] is True and row['run'] == saved['_dunlin_run']
    assert not row.get('truncated')
    assert '任务未完成' in report['text'] and '模型未继续推进' in report['text'] and '用户处理' in report['text']
    assert '任务未完成' in current['text'] and '模型未继续推进' in current['text'] and '用户处理' in current['text']
    assert current['text'] == report['text'] == saved['detail']
    assert case.query('SELECT name,stage,outcome FROM tool_records WHERE chat=?', CHAT) == [
        ('todo_write', 'committed', 'completed')]
    return row, current


def pending_fault(case):
    def respond(messages, tools):
        assert len(case.requests) == 1 and 'todo_write' in tools
        case.fault = 401
        return product.tool('plan-before-fault','todo_write',todos=[dict(content='确认失效路径',status='in_progress')])
    case.respond = respond
    result, saved, outcomes = invoke(case,'pending-401',SIMPLE)
    assert result['state'] == 'failed' and len(case.requests) == 2 and len(outcomes) == 1
    assert 'task_reported' not in saved and 'taskReport' not in saved['_dunlin_turn_outcomes'][0]
    assert SECRET not in str(saved) and FOREIGN not in str(saved)
    assert '整体状态' not in result['text'] and '整体状态' not in outcomes[0]['text']
    assert case.query('SELECT name,stage,outcome FROM tool_records WHERE chat=?',CHAT) == [
        ('todo_write','committed','completed')]


def repeat(case):
    def respond(messages, tools):
        i = len(case.requests)
        assert i <= 8 and 'todo_write' in tools
        return product.tool(f'cycle-{i}', 'todo_write', todos=[dict(content='重新确认边界',status='in_progress')])
    case.respond = respond
    result, saved, outcomes = invoke(case,'repeating-plan',SIMPLE)
    assert result['state'] == 'failed' and saved['task_reported'] is True and len(case.requests) == 8
    assert len(outcomes) == 1 and outcomes[0]['text'] == result['text']
    assert '模型连续提交相同清单' in result['text'] and '用户处理' in result['text']
    assert case.query('SELECT name,stage,outcome FROM tool_records WHERE chat=?',CHAT) == [
        ('todo_write','committed','completed')] * 8


def chain(case):
    old, visible = local_report(case, ['未核验项 A27', '未执行项 B28'])
    case.respond = lambda *_: product.answer(OK)
    follow, saved, outcomes = invoke(case, 'fresh-after-blocked', '新任务，只回复确认。')
    assert follow['state'] == 'completed' and follow['text'] == OK
    assert 'task_reported' not in saved and saved['_dunlin_turn_outcomes'] == [old]
    assert outcomes[0]['text'] == visible['text']
    fault(case, 401)
    follow, saved, outcomes = invoke(case, 'fresh-after-401', '再次确认独立问题。')
    assert follow['state'] == 'completed' and follow['text'] == OK
    assert 'task_reported' not in saved and len(saved['_dunlin_turn_outcomes']) == 2
    assert saved['_dunlin_turn_outcomes'][0] == old and 'taskReport' not in saved['_dunlin_turn_outcomes'][1]
    assert len(case.requests) == 6 and len(outcomes) == 2
    assert case.query('SELECT name FROM tool_records WHERE chat=?', CHAT) == [('todo_write',)]


def injected_label(case):
    # 只向本机回环发送本次构造的字面量，不读取钥匙串或任何真实账户。
    case.synthetic_auth, case.accepted = True, 0
    blocked_steps(case, ['测试清单 ' + SECRET, '确认进度'])
    sdk.dc_open_chat_worker.argtypes, sdk.dc_open_chat_worker.restype = [P,S], P
    sdk.dc_run_with_secret.argtypes, sdk.dc_run_with_secret.restype = [P,S,S,S,C.POINTER(Hooks),S], P
    prompts = []
    hooks = Hooks(None, EV(lambda *_: None), AP(lambda *_: prompts.append(True) or 0), CA(lambda _: 0))
    config = dict(base_url=f'http://127.0.0.1:{case.port}/v1',model='local',protocol='chat',stream=False,
                  desktop_auth='bearer',desktop_tools='ask',max_tokens=256,task_timeout_ms=16000)
    store = sdk.dc_open(os.fsencode(case.state))
    assert store
    try:
        worker = sdk.dc_open_chat_worker(store, CHAT.encode())
        assert worker
        try:
            result = take(sdk.dc_run_with_secret(worker, CHAT.encode(), encode(config),
                                                SIMPLE.encode(), C.byref(hooks), SECRET.encode()))
        finally:
            sdk.dc_close(worker)
    finally:
        sdk.dc_close(store)
    outcomes = case.read('chat.outcomes', chat=CHAT)
    print('AUTH', 'requests', case.accepted, 'state', result.get('status'), 'prompts', len(prompts),
          'hasSecretInReturn', SECRET in str(result), 'hasSecretInDisplay', SECRET in str(outcomes),
          'hasSecretInDetail', SECRET in state(case).get('detail',''), flush=True)
    assert case.accepted == 3 and not prompts and not case.errors
    assert result['status'] == 'failed' and len(outcomes) == 1
    assert SECRET not in str(outcomes)
    assert SECRET not in str(result) and SECRET not in state(case)['detail']
    assert '清单报告包含敏感信息，已隐藏' in result['text'] == outcomes[0]['text']
    assert '用户处理' in result['text'] and 'taskReport' not in result


@lru_cache(maxsize=1)
def swift_host(folder):
    # 直接提取本次源文件中的服务、结算函数及 JSONDecoder 语句，防止重复实现掩盖真实类型差异。
    root = Path('dunlin-copilot/macos/Sources').resolve()
    app = root / 'DunlinApp'
    inbound = (app/'Extensions/InboundMCPHost.swift').read_text()
    workspace = (app/'Workspace/WorkspaceStore.swift').read_text()
    refs = workspace[workspace.index('final class NativeStoreReference:'):
                     workspace.index('final class NativeIdentityReference:')]
    services = inbound[inbound.index('final class NativeMCPService:'):
                       inbound.index('@MainActor final class NativeMCPHost')]
    end = workspace.index('      if let remote { remote.finish(result,secret:secret) }')
    decode = workspace[workspace.rindex('      if let raw {', 0, end):end]
    assert 'JSONDecoder().decode([String: String].self' in decode and 'dc_free(raw)' in decode
    assert 'dc_native_service_finish_with_diagnostic' in services
    source = 'import Foundation\nimport CDesktop\n' + refs + services + """
func execute() throws {
  let path = CommandLine.arguments[1]
  let secret = readLine()!
  guard let db = dc_open(path), dc_bind_identity(db,"local") != 0 else { exit(10) }
  let owner = NativeStoreReference(raw:db)
  guard let service = NativeMCPService(URL(fileURLWithPath:path), owner:owner) else { exit(11) }
  defer { service.close() }
  guard service.catalog(["providers":[["id":"fixture","name":"Fixture","routeID":"loop"]],
                         "models":[["id":"model","name":"Local","model":"local","providerID":"fixture"]],
                         "projects":[["id":"readonly","name":"readonly","available":true]]],ready:true)
    else { exit(12) }
  print("READY"); fflush(stdout)
  var ticket: [String:String]?
  for _ in 0..<700 {
    ticket = service.take()
    if ticket != nil { break }
    Thread.sleep(forTimeInterval:0.03)
  }
  guard let work = ticket, let task = work["id"], let chat = work["target_chat_id"],
        chat == "readonly-agent", work["operation"] == "followup", work["origin"] == "command",
        let prompt = work["prompt"], service.bind(task,chat:chat,model:"model",project:"readonly")
    else { exit(13) }
  let remote = NativeMCPRun(service:service,task:task,tools:work["tools"] ?? "none",
                            commandInput:work["origin"] == "command")
  guard let config = dc_workspace_request(db,#"{"op":"config.model","id":"model","revision":1}"#)
    else { exit(14) }
  let packed = Data(String(cString:config).utf8)
  dc_free(config)
  guard let wrapper = try JSONSerialization.jsonObject(with:packed) as? [String:Any],
        var settings = wrapper["data"] as? [String:Any] else { exit(15) }
  settings["desktop_command_input"] = remote.commandInput
  settings["desktop_native_round_budget"] = true
  settings["desktop_tools"] = remote.tools
  settings["desktop_auth"] = secret.isEmpty ? "none" : "bearer"
  settings["stream"] = true
  let json = String(data:try JSONSerialization.data(withJSONObject:settings),encoding:.utf8)!
  guard service.phase(task,"running"), let worker = dc_open_chat_worker(db,chat) else { exit(16) }
  var committed:Int32 = 0
  let raw = dc_run_native_message_with_knowledge(worker,chat,json,prompt,nil,secret,&committed,nil)
  dc_close(worker)
  if let raw {
    let fields = try JSONSerialization.jsonObject(with:Data(String(cString:raw).utf8)) as! [String:Any]
    let kind = fields["taskReport"].map { String(describing:type(of:$0)) } ?? "absent"
    print("WIRE", fields["status"] ?? "none", "markerType", kind, "committed", committed)
  }
  var result: [String:String] = [:]
""" + decode + """
  print("DECODED",result["status"] ?? "absent","trusted",result["taskReport"] == "blocked")
  remote.finish(result,secret:secret)
  print("FINISHED"); fflush(stdout)
  _ = readLine()
}
try execute()
"""
    print('SWIFT', hashlib.sha256(source.encode()).hexdigest(), flush=True)
    main, binary = folder/'main.swift', folder/'service'
    main.write_text(source)
    subprocess.run(['xcrun', 'swiftc', '-I', str(root/'CDesktop'), '-Xcc', '-I' + str(Path('include').resolve()),
                    '-module-cache-path', str(folder/'cache'), str(main), str(Path(sys.argv[2]).resolve()),
                    '-o', str(binary)], check=True, timeout=70)
    return binary


def native(case, mode, folder):
    host = swift_host(folder)
    secret = SECRET if mode in ('swift-success-secret','swift-blocked-secret') else ''
    case.synthetic_auth, case.accepted = bool(secret), 0
    if mode == 'swift-401':
        case.fault = 401
    elif mode.startswith('swift-blocked'):
        blocked_steps(case, ['测试清单 ' + secret, '确认进度'])
    else:
        case.respond = lambda *_: product.answer(OK + secret)
    proc = subprocess.Popen([str(host), str(case.state)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, cwd=case.base)
    try:
        proc.stdin.write(secret.encode() + b'\n')
        proc.stdin.flush()
        assert select.select([proc.stdout], [], [], 10)[0] and proc.stdout.readline() == b'READY\n'
        task = case.follow(mode, SIMPLE, CHAT)
        deadline = time.monotonic() + 35
        while time.monotonic() < deadline:
            result = case.call('status',task)['data']
            if result['state'] in ('completed','failed','unknown','cancelled'):
                break
            if proc.poll() is not None:
                break
            time.sleep(.08)
        output, errors = proc.communicate(input=b'close\n',timeout=12)
        assert SECRET.encode() not in output + errors and FOREIGN.encode() not in output + errors
        print('NATIVE', mode, proc.returncode, output.decode().strip(), 'CLI', result['state'],
              'redacted', result.get('credential_redacted'), flush=True)
        assert proc.returncode == 0 and b'FINISHED' in output and not case.errors
        assert SECRET not in str(result) and FOREIGN not in str(result)
        assert not case.reviews and not case.read('grants.list',chat=CHAT)
        assert case.accepted == (len(case.requests) if secret else 0)
        if mode.startswith('swift-blocked'):
            assert b'DECODED failed trusted true' in output and result['state'] == 'failed'
            assert '任务未完成' in result['text'] and '用户处理' in result['text']
            assert len(case.requests) == 3 and SECRET not in str(case.read('chat.outcomes',chat=CHAT))
            assert result['text'] == case.read('chat.outcomes',chat=CHAT)[0]['text']
            assert ('包含敏感信息，已隐藏' if secret else '模型未继续推进') in result['text']
        elif mode == 'swift-401':
            assert b'DECODED failed trusted false' in output and result['state'] == 'failed'
            assert result['text'] == 'Native turn status: failed' and len(case.requests) == 1
            assert SECRET not in str(case.read('chat.outcomes',chat=CHAT))
        else:
            assert b'DECODED completed trusted false' in output and result['state'] == 'completed'
            assert result['text'] == OK + ('[credential redacted]' if secret else '')
            assert len(case.requests) == 1
            if secret:
                assert result['credential_redacted'] is True
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=8)


def main():
    cases = {'service-400': lambda c: fault(c, 400), 'service-401': lambda c: fault(c, 401),
             'service-200': lambda c: fault(c, 200), 'pending-401': pending_fault, 'repeat': repeat,
             'blocked-fresh-401-fresh': chain,
             'long': lambda c: local_report(c, [f'待处理 {i:02d} ' + '核对测试文件' * 4 for i in range(26)]),
             'auth': injected_label}
    failed = []
    tmp = tempfile.TemporaryDirectory(prefix='swift-feedback-',dir=Path('build').resolve())
    for key in ('swift-blocked','swift-401','swift-success','swift-success-secret','swift-blocked-secret'):
        cases[key] = lambda c, key=key: native(c, key, Path(tmp.name))
    previous = product.Command
    product.Command = LocalCommand
    try:
        for name in sys.argv[3:] or cases:
            try:
                with product.project('feedback-' + name, peer=LocalPeer) as case:
                    cases[name](case)
                print('pass', name, flush=True)
            except Exception:
                traceback.print_exc()
                print('fail', name, flush=True)
                failed.append(name)
    finally:
        product.Command = previous
        tmp.cleanup()
    return int(bool(failed))


if __name__ == '__main__':
    raise SystemExit(main())
