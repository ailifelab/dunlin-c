"""真实 SDK 请求与只读预算预览。仅使用独立回环和合成项目，不启动任何产品进程。"""
import ctypes as C
import json
import sys
from pathlib import Path
from desktop_budget_preview import Fixture,encode,sha,require,P,S


def stream_fixture(f):
    # 采用与预览一致的流式响应，保留实际 HTTP，禁止以收发协议差异替代工具差异。
    class Reply(f.server.RequestHandlerClass):
        def do_POST(self):
            raw=self.rfile.read(int(self.headers["Content-Length"]))
            f.seen.append(dict(method="POST",path=self.path,raw=raw.decode(),
                               authorization=self.headers.get("Authorization")))
            f.write(f"stream-{len(f.seen):03d}.json",json.loads(raw))
            message=encode(dict(choices=[dict(index=0,delta=dict(role="assistant",content="预算校核已完成。"),finish_reason=None)]))
            end=encode(dict(choices=[dict(index=0,delta={},finish_reason="stop")]))
            data=b"data: "+message+b"\n\ndata: "+end+b"\n\ndata: [DONE]\n\n"
            self.send_response(200)
            self.send_header("Content-Type","text/event-stream")
            self.send_header("Content-Length",str(len(data)))
            self.end_headers()
            self.wfile.write(data)
    f.server.RequestHandlerClass=Reply


def send(f,host,chat,text,context,profile):
    settings=f.ok("config.model",id="fixture",revision=f.registry["revision"])
    assert settings["desktop_profile_id"]=="fixture"
    settings.update(desktop_context=context,desktop_project_context=[],desktop_tools=f.project["policy"],
                    stream=True,max_tokens=context["requestedOutput"],**profile)
    if host=="command":
        settings.update(desktop_native_round_budget=True,desktop_command_input=True)
    committed=C.c_int(-1)
    common=[f.store,chat.encode(),encode(settings),text.encode(),C.byref(f.hooks),b"",None,C.byref(committed)]
    if host=="sdk":
        outcome=f.value(f.lib.dc_run_message_with_secret(*common))
    else:
        abi=[P,S,S,S,P,S,S,C.POINTER(C.c_int),P,P]
        if host=="command":
            execute=f.lib.dc_run_message_with_knowledge
            execute.argtypes,execute.restype=abi,P
            outcome=f.value(execute(*common,None,None))
        else:
            # 与前台入口相同的借用期。无密钥、无读取/写入回调，测试不加载真实钥匙串。
            vault=(P*3)()
            execute=f.lib.dc_run_message_with_live_permissions
            execute.argtypes,execute.restype=abi+[P,P],P
            outcome=f.value(execute(*common,C.byref(vault),None,None,None))
    require(outcome["status"]=="completed" and committed.value==1,outcome,committed.value)
    return outcome


def trace(f,chat):
    f.lib.dc_read_view.argtypes,f.lib.dc_read_view.restype=[S,S],P
    def read(op,**kw):
        out=f.value(f.lib.dc_read_view(str(f.data).encode(),encode(dict(op=op,chat=chat,**kw))))
        require(out["ok"],out)
        return out["data"]["items"]
    seg=read("trace.segments")[0]
    final,=read("trace.events",segment=seg["id"],kind="context.target.final")
    return final["body"]


def run(library,stage):
    f=Fixture(library,stage)
    print(f.root)
    stream_fixture(f)
    failed=[]
    try:
        for scope in ("ask","readOnly"):
            f.project=f.ok("projects.update",**dict(f.project,policy=scope))
            for host in ("sdk","command","copilot"):
                for legacy in (False,True):
                    label=f"{scope}-{host}-"+("explicit" if legacy else "default")
                    chat=f.chat(label)
                    question="请直接回复一句，禁止调用任何工具。"
                    context=dict(f.policy,selectedLimit=16384)
                    profile=dict(desktop_file_profile="dsh-rc3") if legacy else {}
                    flags=dict(interactiveHost=True) if host!="sdk" else {}
                    n=len(f.seen)
                    preview=f.preview(chat,question,policy=context,**flags,**profile)
                    require(len(f.seen)==n,"预览触发了外部请求")
                    send(f,host,chat,question,context,profile)
                    require(len(f.seen)==n+1 and not f.seen[-1]["authorization"] and not f.approvals and not f.errors)
                    wire=json.loads(f.seen[-1]["raw"])
                    actual=trace(f,chat)
                    expected=preview["targetView"]
                    system,=[m["content"] for m in wire["messages"] if m["role"]=="system"]
                    names=[row["function"]["name"] for row in wire["tools"]]
                    facts=dict(label=label,counts=[preview["toolCount"],len(names)],input=[preview["fullInput"],f.wire_cost(wire)],
                               system=sha(system.encode())==preview["systemPromptHash"],
                               envelope=[expected["fullEnvelope"],actual["fullEnvelope"]],tools=names,
                               raw=sha(f.seen[-1]["raw"].encode()))
                    f.write(f"{label}.json",dict(profile=profile,preview=preview,actual=actual,observation=facts))
                    print(json.dumps(facts,ensure_ascii=False))
                    if not (preview["toolCount"]==len(names) and preview["protectedInput"]==preview["fullInput"]==f.wire_cost(wire)
                            and facts["system"] and all(expected[k]==actual[k] for k in
                            ("fullEnvelope","protectedEnvelope","target","capabilities","fullInput","protectedInput"))
                            and "context_search" in names
                            and ("exec" in names)==(legacy and scope=="ask")
                            and ("shell" in names)==(scope=="ask")
                            and ("delegate_parallel" in names)==(host!="sdk" and scope=="ask")):
                        failed.append(label)
        require(not failed,failed)
    finally:
        f.close()


if __name__=="__main__":
    assert sys.platform=="darwin" and __debug__
    lib,root=[Path(item).resolve(strict=True) for item in sys.argv[1:]]
    assert root.is_relative_to(Path.cwd()/"build/mac-live/memory-recent")
    run(lib,root)
