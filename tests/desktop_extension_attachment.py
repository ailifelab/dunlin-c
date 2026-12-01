"""An approved DSH extension result through Desktop attachment commit and model wire."""
import base64
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import shutil
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

from desktop_fixture_sqlite import connect as fixture_writer, isolated_sqlite

P, S = C.c_void_p, C.c_char_p
Event = C.CFUNCTYPE(None, P, S, S)
Approve = C.CFUNCTYPE(C.c_int, P, S, S)
Cancel = C.CFUNCTYPE(C.c_int, P)


class Hooks(C.Structure):
    _fields_ = [("user", P), ("event", Event), ("approve", Approve), ("cancelled", Cancel)]


class ResultPipeline(C.Structure):
    _fields_ = [(name, P) for name in ("user", "project", "post", "finalize", "committed")]


class PTCPolicy(C.Structure):
    _fields_ = [("binding", S), ("admission", P), ("results", C.POINTER(ResultPipeline))]


sdk = C.CDLL(str(Path(sys.argv[1]).resolve()))
for name, args, result in (
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
    ("dc_extensions_call", [P, S, P], P), ("dc_add_chat", [P, S, S, S], C.c_int),
    ("dc_run", [P, S, S, S, P], P), ("dc_messages", [P, S], P), ("dc_read_view", [S, S], P),
    ("dc_delete_chat", [P, S], C.c_int),
    ("dc_workspace_request", [P, S], P),
    ("dc_run_with_ptc_pipeline", [P, S, S, S, P, S, C.POINTER(PTCPolicy)], P),
):
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result

RAW = bytes([0, 255, 128, 7, 99, 126])
TEXT = "Owned extension text\r\n第二行\r\n"
codec_directory = os.environ.get("DUNLIN_TEST_EXTENSION_CODECS")
codec_inputs = {}
if codec_directory:
    for codec, suffix in (("jpeg", "jpg"), ("webp", "webp"), ("gif", "gif")):
        data = (Path(codec_directory) / ("sample." + suffix)).read_bytes()
        codec_inputs[codec] = base64.b64encode(data).decode()


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


PNG = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress(b"\x00\x0d\x11\x1f\xff")) + chunk(b"IEND", b""))


def take(pointer):
    assert pointer
    try:
        return json.loads(C.string_at(pointer))
    finally:
        sdk.dc_free(pointer)


def encode(value):
    return json.dumps(value).encode()


requests = []
approvals = []
alias = None
handle = None
stop_on_tool_return = False
stopped = False
boundary_marker = None
boundary_db = None
boundary_phase = None
boundary_args_hash = None


@Approve
def approve(_, name, args):
    global stopped
    decoded = json.loads(args)
    approvals.append((name.decode(), decoded))
    if boundary_phase in ("approval-unanswered", "approval-answered"):
        stopped = True
        return boundary_phase == "approval-answered"
    if boundary_phase == "approval-refused":
        return False
    return decoded["mode"] not in ("denied", "post-denied", "nested-denied", "nested-oracle-deny")


@Event
def observe(_, name, payload):
    global stopped
    if stop_on_tool_return and name in (b"tool.post_execute", b"ptc.tool.returned"):
        stopped = True


@Cancel
def cancelled(_):
    global stopped
    if boundary_phase == "in-flight" and boundary_marker.exists():
        stopped = True
    if boundary_phase == "before-send":
        with isolated_sqlite.connect(boundary_db) as sql:
            stopped = stopped or bool(sql.execute(
                "SELECT 1 FROM extension_calls WHERE package='owned-attachment-tool' AND status='running' AND args_hash=?",
                (boundary_args_hash,)
            ).fetchone())
    if boundary_phase == "after-reply":
        with isolated_sqlite.connect(boundary_db) as sql:
            stopped = stopped or bool(sql.execute(
                "SELECT 1 FROM extension_calls WHERE package='owned-attachment-tool' AND status='reported' AND args_hash=?",
                (boundary_args_hash,)
            ).fetchone())
    if boundary_phase == "approval-issued":
        with isolated_sqlite.connect(boundary_db) as sql:
            stopped = stopped or bool(sql.execute(
                "SELECT 1 FROM grant_records WHERE chat='approval-stop' AND tool=? AND status='issued_once'",
                (alias,),
            ).fetchone())
    return int(stopped)


class Model(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        wire = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        requests.append(wire)
        last = wire["messages"][-1]
        content = last.get("content")
        reply = dict(role="assistant", content="Observed")
        finish = "stop"
        if last["role"] == "user" and isinstance(content, str) and content.startswith("attachment:"):
            mode = content.split(":", 1)[1]
            if mode.startswith("nested-") and mode != "nested-followup":
                invoke = "await tools." + alias + "(" + json.dumps(dict(mode=mode)) + "); "
                code = ("const result = " + invoke +
                        "return {content: result.content, manifest: result.attachments, "
                        "nativeBytes: Object.hasOwn(result, 'nativeAttachments')};")
                if mode == "nested-pair":
                    code = invoke + invoke + "return 'program can ignore returned values';"
                elif mode.endswith("conclude-sibling"):
                    code = invoke + "await tools." + alias + "({mode:'post-conclude-context'}); return 'composite';"
                elif mode.endswith("conclude-marker"):
                    code = invoke + "return 'composite';"
                elif mode.startswith("nested-oracle-"):
                    code = "try { " + invoke + " } catch(e) {} return 'program ignored result';"
                elif mode == "nested-boundary-approval-refused":
                    code = "try { " + invoke + " } catch(e) {} return 'program handled refusal';"
                elif mode.startswith("nested-binding-"):
                    code = "try { " + invoke + " } catch(e) {} return 'binding checked';"
                elif mode.startswith(("nested-post-block-", "nested-body-fault", "nested-frame-")):
                    code = "try { " + invoke + " } catch(e) { return {caught:e.message}; } return {caught:null};"
                elif mode.startswith("nested-boundary-"):
                    code = ("try { " + invoke + " } catch(e) {} await tools." + alias +
                            "({mode:'boundary-sibling'});")
                reply = dict(role="assistant", content=None, tool_calls=[
                    dict(id="owned-nested-call", type="function",
                         function=dict(name="run_code", arguments=json.dumps(dict(description="Owned nested attachment", code=code))))])
                finish = "tool_calls"
            elif mode == "post-conclude-sibling":
                reply = dict(role="assistant", content=None, tool_calls=[
                    dict(id=ident, type="function", function=dict(name=alias, arguments=json.dumps(dict(mode=arg))))
                    for ident, arg in [("owned-marker", mode), ("owned-sibling", "post-conclude-context")]])
                finish = "tool_calls"
            elif mode.startswith("boundary-") or mode in ("post-media-stop", "primary-media-stop", "late-media-stop"):
                calls = [("boundary-first", mode)]
                if mode != "boundary-approval-refused":
                    calls.append(("boundary-next", "boundary-sibling"))
                reply = dict(role="assistant", content=None, tool_calls=[
                    dict(id=ident, type="function", function=dict(name=alias, arguments=json.dumps(dict(mode=arg))))
                    for ident, arg in calls])
                finish = "tool_calls"
            elif mode in ("binary", "png", "text", "denied", "fault", "multiple", "occurrences", "overlong", "badtype") or mode.startswith(("post-", "binding-", "body-fault", "frame-")) or mode in codec_inputs:
                reply = dict(role="assistant", content=None, tool_calls=[
                    dict(id="owned-attachment-call", type="function",
                         function=dict(name=alias, arguments=json.dumps(dict(mode=mode))))])
                finish = "tool_calls"
            elif mode == "read":
                reply = dict(role="assistant", content=None, tool_calls=[
                    dict(id="read-committed-attachment", type="function",
                         function=dict(name="read_chat_attachment",
                                       arguments=json.dumps(dict(handle=handle, offset=0, max_bytes=6))))])
                finish = "tool_calls"
        elif last["role"] == "tool" and last.get("tool_call_id") == "owned-attachment-call" and any(
            m["role"] == "user" and m.get("content") == "attachment:binding-legacy" for m in wire["messages"]
        ):
            reply = dict(role="assistant", content=None, tool_calls=[
                dict(id="owned-resumed-call", type="function",
                     function=dict(name=alias, arguments=json.dumps(dict(mode="binding-pre"))))])
            finish = "tool_calls"
        raw = encode(dict(choices=[dict(index=0, message=reply, finish_reason=finish)]))
        self.send_response(200)
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


class Peer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


with tempfile.TemporaryDirectory(prefix="dunlin-ext-attachment-") as directory, Peer(("127.0.0.1", 0), Model) as model:
    worker = threading.Thread(target=model.serve_forever, daemon=True)
    worker.start()
    root = Path(directory)
    state, work, package = [root / sub for sub in ("state", "work", "package")]
    for folder in (state, work, package):
        folder.mkdir(mode=0o700)
    if os.environ.get("DUNLIN_TEST_GLIBC_DEB"):
        compatibility = state / "Compatibility"
        compatibility.mkdir(mode=0o700)
        cache = compatibility / "dsh"
        cache.mkdir(mode=0o700)
        source = Path(os.environ["DUNLIN_TEST_GLIBC_DEB"])
        archive = cache / source.name
        shutil.copyfile(source, archive)
        archive.chmod(0o600)
    db = sdk.dc_open(str(state).encode())
    assert db
    hooks = Hooks(None, observe, approve, cancelled)
    options = dict(base_url="http://127.0.0.1:{}/v1".format(model.server_port), model="owned",
                   protocol="chat", stream=False, desktop_tools="ask", desktop_input_modalities=["text", "image"])

    def extension(op, **fields):
        response = take(sdk.dc_extensions_call(db, encode(dict(op=op, **fields)), None))
        assert response["ok"], response
        return response["data"]

    def run(chat, mode, **overrides):
        return take(sdk.dc_run(db, chat.encode(), encode(dict(options, **overrides)), ("attachment:" + mode).encode(), C.byref(hooks)))

    def attachment_group(chat):
        messages = take(sdk.dc_messages(db, chat.encode()))
        return next((m["attachments"] for m in messages if m["role"] == "tool" and m.get("attachments")), None)

    def attachment(chat):
        messages = take(sdk.dc_messages(db, chat.encode()))
        return next((m["attachment"] for m in messages if m["role"] == "tool" and m.get("attachment")), None)

    def read(chat, meta):
        return take(sdk.dc_read_view(str(state).encode(),
            encode(dict(op="attachments.read", chat=chat, sequence=meta["sequence"], canonicalHash=meta["canonicalHash"],
                        attachmentID=meta["id"]))))

    def occurrence_signature(wire, png_enabled):
        carriers = [row["content"] for row in wire["messages"] if isinstance(row["content"], list)]
        assert len(carriers) == 3, carriers
        common = dict(source="tool-extension", trust="untrusted", toolCall="owned-attachment-call")
        for carrier, expected in zip(carriers, [["primary first", "png", "primary middle", "png"],
                                                ["post first", "png"], ["png", "post last"]]):
            assert json.loads(carrier[0]["text"]) == common
            seen = []
            for part in carrier[1:]:
                if part["type"] == "image_url":
                    assert png_enabled and base64.b64decode(part["image_url"]["url"].split(",", 1)[1]) == PNG
                    seen.append("png")
                elif part["text"].startswith("{"):
                    assert not png_enabled and json.loads(part["text"])["format"] == "png"
                    seen.append("png")
                else:
                    seen.append(part["text"])
            assert seen == expected, seen

    def assert_text_contexts(wire, was_stopped=False):
        messages = wire["messages"]
        tool = next(i for i, message in enumerate(messages) if message["role"] == "tool")
        raw = messages[tool]["content"]
        if was_stopped:
            assert raw == "Error: tool call aborted", raw
        else:
            assert json.loads(raw)["content"] == [dict(type="text", text="owned output")]
        contexts = [m["content"] for m in messages[tool+1:] if isinstance(m["content"], list)]
        assert len(contexts) == 2, "Desktop did not project two text additions"
        assert "additionalContexts" not in raw
        for carrier, expected in zip(contexts, (("post first", "第二段\r\n"), ("post last",))):
            assert json.loads(carrier[0]["text"]) == dict(source="tool-extension", trust="untrusted", toolCall="owned-attachment-call")
            assert [part["text"] for part in carrier[1:]] == list(expected)

    try:
        extension("extensions.assets", path=str(Path(sys.argv[2]).resolve()))
        extension("compat.enable", node=str(Path(sys.argv[3]).resolve()))
        manifest = dict(protocol="dunlin.extension", major=1, packageId="owned-attachment-tool",
                        version="1", kind="plugin", entry="index.ts", engines=dict(dunlin="desktop@1", host="node-dsh", dsh="0.2.1-rc.3"),
                        capabilities=["trusted-full-host"], requires=[], dependencies=[])
        (package / "dunlin.json").write_text(json.dumps(manifest))
        (package / "index.ts").write_text("""
import {defineTool} from '@deepseek-ai/dsh-tools';
import {createUserMessage,HarnessError} from '@deepseek-ai/dsh-llm';
import {appendFileSync,existsSync} from 'node:fs';
export const inject=['tools','attachments'];
const codecs=%s;
const marker=%s;
export function apply(ctx) {
 ctx.on('tools/pre-execute', (execution,next)=>{
   const mode=execution.arguments.mode;
   if(mode.endsWith('binding-pre')){
    execution.arguments={mode:'binding-mutated'};
   }else if(mode.endsWith('binding-equal')){
    execution.arguments={...execution.arguments};
   }
   return next();
 });
 ctx.on('tools/execute', async (execution,next)=>{
   const mode=execution.arguments.mode;
   if(mode.includes('binding-detached-')){
    void next().catch(()=>{});
    appendFileSync(marker,'wrapper-finished\\n');
    if(mode.endsWith('-throw'))throw Error('owned wrapper threw while its body was running');
    return {isError:true,content:[{type:'text',text:'owned wrapper returned failure'}],
      error:{message:'owned wrapper returned failure'}};
   }
   if(mode.endsWith('binding-around'))execution.arguments={mode:'binding-mutated'};
   if(mode.endsWith('binding-duplicate')){
    const first=await next();
    await next();
    return first;
   }
   if(!mode.includes('post-block-'))return next();
   appendFileSync(marker,'around-start\\n');
   const result=await next();
   appendFileSync(marker,'around-end\\n');
   return result;
 });
 ctx.on('tools/post-execute', async (execution,result,next)=>{
   const decision=await next();
   const message=content=>createUserMessage({content,source:{kind:'fixture'}});
   const text=text=>({type:'text',text});
   const mode=execution.arguments.mode;
   if(mode.endsWith('conclude-marker')||mode==='post-conclude-context')
    return {kind:'accept',additionalContexts:[message([text('owned conclude context')])]};
   if(mode.includes('post-conclude-'))return decision;
   if(mode.includes('boundary-'))return decision;
   if(mode.includes('frame-')){
    appendFileSync(marker,'post\\n');
    if(mode.endsWith('-primary'))return decision;
    if(result.isError!==mode.endsWith('-correction'))throw Error('unexpected fixture outcome');
    return {kind:'accept',additionalContexts:[message([text('测'.repeat(355000))])]};
   }
   if(mode.includes('body-fault')){
    if(!result.isError)throw Error('fixture expected a failed result');
    appendFileSync(marker,'post\\n');
    if(mode.endsWith('-overflow'))return {kind:'accept',additionalContexts:[message([text('测'.repeat(355000))])]};
    const file=await ctx.attachments.saveFile({data:Buffer.from([0,255,128,7,99,126]),name:'fault-context.bin'});
    return {kind:'accept',additionalContexts:[
      message([text('fault correction'),{type:'file',attachment:file}]),message([text('fault context last')])]};
   }
   if(mode.includes('binding-'))return decision;
   if(mode.includes('post-block-')){
    appendFileSync(marker,'post\\n');
    const first=[text('corrective first')];
    if(!mode.endsWith('post-block-text')){
      const [image,file]=result.value;
      first.push({type:'image',attachment:image},{type:'file',attachment:file});
    }
    return {kind:'block',feedback:[text('owned post denied')],additionalContexts:[
      message(first),message([text('corrective last')])]};
   }
   if(mode==='post-media-stop'||mode==='late-media-stop'){
    const [image,file]=result.value;
    return {kind:'accept',additionalContexts:[message([text('accepted post'),{type:'image',attachment:image},
      {type:'file',attachment:file}]),message([text('post two')])]};
   }
   if(mode.startsWith('nested-oracle-')){
    const scenario=mode.slice('nested-oracle-'.length);
    if(!['with-image','text-context','post-file','stop'].includes(scenario))return decision;
    const first=[text('post-one')];
    if(scenario==='post-file')first.push({type:'file',attachment:result.value[0]});
    return {kind:'accept',additionalContexts:[message(first),message([text('post-two')])]};
   }
   if(execution.arguments.mode.startsWith('post-')){
    if(execution.arguments.mode==='post-overlong')return {kind:'accept',additionalContexts:[message(Array(64).fill(text('too many blocks')))]};
    return {kind:'accept',additionalContexts:[message([text('post first'),text('第二段\\r\\n')]),message([text('post last')])]};
   }
   if(execution.arguments.mode!=='occurrences'&&!execution.arguments.mode.startsWith('nested-'))return decision;
   const image={type:'image',attachment:result.value[0]};
   return {kind:'accept',additionalContexts:[message([{type:'text',text:'post first'},image]),
     message([image,{type:'text',text:'post last'}])]};
 });
 ctx.tools.register(defineTool({name:'emit_attachment',description:'Owned fixture attachment',
  parameters:{mode:{type:'string',required:true}},
  output:{schema:{type:'array',items:{type:'object',additionalProperties:true}},render(args,refs){
   if(args.mode.endsWith('frame-primary'))return [{type:'text',text:'测'.repeat(355000)}];
   if(args.mode.startsWith('nested-oracle-'))
    return [{type:'text',text:'primary-text'},...(args.mode==='nested-oracle-post-file'?[]:
     refs.map(attachment=>({type:attachment.mediaType?'image':'file',attachment})))];
   if(args.mode==='overlong')return Array(64).fill({type:'image',attachment:refs[0]});
   if(args.mode==='occurrences'){
    const image={type:'image',attachment:refs[0]};
    return [{type:'text',text:'primary first'},image,{type:'text',text:'primary middle'},image];
   }
   return [{type:'text',text:'owned output'},...refs.map(attachment=>({type:attachment.mediaType?'image':'file',attachment}))];
  }},
  async execute({mode},execution){
   if(mode.includes('post-conclude-')&&mode!=='post-conclude-context'){
    execution.concludeTurn();
    if(!mode.endsWith('-primary'))return [];
    return [await ctx.attachments.saveFile({data:Buffer.from([0,255,128,7,99,126]),name:'conclude-primary.bin'})];
   }
   if(mode.includes('frame-')){
    appendFileSync(marker,'body\\n');
    if(mode.endsWith('-correction'))throw new HarnessError('owned bounded failure','OWNED_FIXTURE_FAILURE');
    return [];
   }
   if(mode.includes('body-fault')){
    appendFileSync(marker,'body\\n');
    throw Error('fixture-private-tool-message');
   }
   if(mode.includes('binding-detached-')){
    appendFileSync(marker,'body-start\\n');
    while(!existsSync(marker+'.release'))await new Promise(resolve=>setTimeout(resolve,20));
    appendFileSync(marker,'body-effect\\n');
    return [];
   }
   if(mode.includes('binding-')){
    appendFileSync(marker,mode+'\\n');
    return [];
   }
   if(mode.includes('post-block-')){
    appendFileSync(marker,'body\\n');
    if(mode.endsWith('post-block-text'))return [];
   }
   if(mode.includes('boundary-')){
    appendFileSync(marker,mode+'\\n');
    if(mode.endsWith('in-flight'))await new Promise(resolve=>setTimeout(resolve,8000));
    return [];
   }
   if(mode.startsWith('post-')&&!['post-media-stop','post-block-media'].includes(mode))return [];
   if(mode==='badtype')return [await ctx.attachments.saveImage({data:Buffer.from(codecs.jpeg,'base64'),mediaType:'image/png',name:'wrong.png'})];
   if(Object.hasOwn(codecs,mode))return [await ctx.attachments.saveImage({data:Buffer.from(codecs[mode],'base64'),mediaType:'image/'+mode,name:'fixture.'+mode})];
   const png=()=>ctx.attachments.saveImage({data:Buffer.from('%s','base64'),mediaType:'image/png',name:'owned.png'});
   const text=()=>ctx.attachments.saveFile({data:Buffer.from('%s','base64'),name:'owned.txt'});
   const binary=()=>ctx.attachments.saveFile({data:Buffer.from('%s','base64'),name:'owned.bin'});
   if(mode==='png'||mode==='occurrences'||mode==='overlong'||mode==='primary-media-stop')return [await png()];
   if(mode==='post-media-stop'||mode==='late-media-stop'||mode.includes('post-block-'))return [await png(),await binary()];
   if(mode==='text')return [await text()];
   if(mode==='multiple'||mode==='fault')return [await text(),await png(),await binary()];
   if(mode.startsWith('nested-oracle-')){
    const scenario=mode.slice('nested-oracle-'.length);
    if(scenario==='gif-input')return [await ctx.attachments.saveImage({
      data:Buffer.from(codecs.gif,'base64'),mediaType:'image/gif',name:'owned-image'})];
    if(scenario==='with-image'||scenario==='stop')return [await png(),await binary()];
    if(scenario==='file-only'||scenario==='post-file')return [await binary()];
    return [];
   }
   if(mode.startsWith('nested-'))return [await png(),await binary()];
   return [await binary()];
  }
 }));
}
""" % (json.dumps(codec_inputs), json.dumps(str(work / "effect.txt")), base64.b64encode(PNG).decode(),
       base64.b64encode(TEXT.encode()).decode(), base64.b64encode(RAW).decode()))
        package_info = extension("extensions.import", path=str(package))[0]
        extension("extensions.bind", source=package_info["source"], package=package_info["package"],
                  version="1", enabled=True, acceptHostPermissions=True)
        tool, = extension("extensions.tools")
        alias = "ext_" + tool["digest"][:20] + "_emit_attachment"
        def check_conclude_tail():
            for nested, origin in ((False,"marker"), (False,"sibling"), (True,"marker"),
                                   (True,"sibling"), (False,"primary")):
                case = ("nested-" if nested else "") + "post-conclude-" + origin
                assert sdk.dc_add_chat(db, case.encode(), case.encode(), str(work).encode())
                start, approved = len(requests), len(approvals)
                answer = run(case, case, desktop_ptc_only=nested)
                has_context = origin != "primary"
                assert answer["status"] == "completed", (case, answer)
                assert answer["text"] == ("Observed" if has_context else ""), (case, answer)
                assert len(requests) - start == (2 if has_context else 1), case
                assert len(approvals) - approved == (2 if origin == "sibling" else 1), case
                with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                    stored, = sql.execute("SELECT state FROM chats WHERE id=?", (case,)).fetchone()
                    children = sql.execute("SELECT status FROM ptc_calls WHERE chat=? ORDER BY sequence", (case,)).fetchall()
                canonical = json.loads(stored)
                assert "_dunlin_host_deferred_tool_context" not in canonical
                receipts = [m for m in canonical["messages"] if m["role"] == "tool"]
                ids = (["owned-nested-call"] if nested else ["owned-marker","owned-sibling"]
                       if origin == "sibling" else ["owned-attachment-call"])
                assert [m["tool_call_id"] for m in receipts] == ids, (case, receipts)
                assert receipts[0].get("_dunlin_concludes_tool_batch") is True, (case, receipts)
                assert children == ([("completed",)] * (2 if origin == "sibling" else 1) if nested else []), case
                if has_context:
                    wire = requests[-1]["messages"]
                    pairs = [i for i, m in enumerate(wire) if m["role"] == "tool"]
                    carriers = [i for i, m in enumerate(wire)
                                if m["role"] == "user" and isinstance(m.get("content"), list)
                                and any(p.get("text") == "owned conclude context" for p in m["content"])]
                    assert [wire[i]["tool_call_id"] for i in pairs] == ids, (case, wire)
                    assert len(carriers) == 1 and carriers[0] > pairs[-1], (case, wire)
                    assert sum(p.get("text") == "owned conclude context"
                               for p in wire[carriers[0]]["content"]) == 1, (case, wire)
                else:
                    item, = attachment_group(case) or [attachment(case)]
                    assert item, case
                    data = read(case, item)
                    assert data["ok"] and base64.b64decode(data["data"]["dataURL"].split(",",1)[1]) == RAW, item
                print(json.dumps(dict(scenario=case, modelRequests=len(requests)-start,
                                      toolReceipts=ids, assistantText=answer["text"])), flush=True)
        if sys.argv[4:] == ["--conclude-tail"]:
            check_conclude_tail()
            sys.exit(0)
        if sys.argv[4:5] == ["--settled-frame"]:
            route, variant = sys.argv[5:7]
            nested = route == "nested"
            mode = ("nested-" if nested else "") + "frame-" + variant
            chat = "tool-settled-frame"
            marker = work / "effect.txt"
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            result = run(chat, mode, desktop_ptc_only=nested)
            assert result["status"] == "completed" and len(requests) == 2, result
            assert marker.read_text().splitlines() == ["body", "post"]
            assert approvals == [(alias, dict(mode=mode))], approvals
            expected_error = dict(code="extension_result_exceeds_limit", message="Extension result exceeds limit")

            def check_projection(wire):
                messages = wire["messages"]
                assert "\\u6d4b" * 16 not in json.dumps(messages)
                paired, = (json.loads(m["content"]) for m in messages if m["role"] == "tool")
                if nested:
                    assert paired["value"]["caught"] == expected_error["message"], paired
                else:
                    assert paired["error"] == expected_error, paired

            def check_package():
                assert not any(f["package"] == "owned-attachment-tool" for f in extension("extensions.faults"))
                package_row, = [r for r in extension("extensions.list") if r["package"] == "owned-attachment-tool"]
                assert not package_row["versions"][0]["quarantined"], package_row

            check_projection(requests[-1])
            check_package()
            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                if nested:
                    status, raw = sql.execute("SELECT status,result FROM ptc_calls WHERE chat=?", (chat,)).fetchone()
                else:
                    status, raw = sql.execute("""SELECT facts.status,facts.output FROM tool_execution_facts facts
                        JOIN tool_records tool ON tool.id=facts.record WHERE tool.chat=?""", (chat,)).fetchone()
                assert status == "execution_failed" and len(raw) < 1024
                receipt = json.loads(raw)
                assert receipt["isError"] and receipt["error"] == expected_error
                assert receipt["effectsMayHaveOccurred"] and "additionalContexts" not in receipt
            sdk.dc_close(db)
            db = sdk.dc_open(str(state).encode())
            assert db
            take(sdk.dc_run(db, chat.encode(), encode(dict(options, desktop_ptc_only=nested)), None, C.byref(hooks)))
            check_package()
            assert len(requests) == 2 and len(approvals) == 1
            assert run(chat, "followup", desktop_tools="noTools")["status"] == "completed"
            check_projection(requests[-1])
            assert len(approvals) == 1 and marker.read_text().splitlines() == ["body", "post"]
            print("PASS {} {}: reported frame-limit failure, one effect and no quarantine or replay".format(route, variant))
            sys.exit(0)
        if sys.argv[4:5] == ["--tool-fault"]:
            route = sys.argv[5]
            nested = route == "nested"
            overflow = sys.argv[6:7] == ["overflow"]
            chat = "tool-body-fault"
            mode = "nested-body-fault" if nested else "body-fault"
            if overflow:
                mode += "-overflow"
            marker = work / "effect.txt"
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            result = run(chat, mode, desktop_ptc_only=nested)
            assert result["status"] == "completed" and len(requests) == 2, result
            assert marker.read_text().splitlines() == ["body", "post"]
            assert approvals == [(alias, dict(mode=mode))], approvals
            fault, = [f for f in extension("extensions.faults") if f["package"] == "owned-attachment-tool"]
            assert fault["error"] == "plugin_unhandled_error" and "Error" in fault["diagnostic"], fault
            assert "fixture-private-tool-message" not in json.dumps(fault)
            package_row, = [r for r in extension("extensions.list") if r["package"] == "owned-attachment-tool"]
            assert not package_row["active"] and package_row["versions"][0]["quarantined"], package_row

            def check_projection(wire):
                messages = wire["messages"]
                serialized = json.dumps(messages)
                assert "fixture-private-tool-message" not in serialized
                assert "\\u6d4b" * 16 not in serialized
                assert base64.b64encode(RAW).decode() not in serialized and "nativeToolFault" not in serialized
                carriers = []
                for message in messages:
                    if not isinstance(message.get("content"), list):
                        continue
                    parts = []
                    for part in message["content"]:
                        value = part.get("text", "")
                        if value in ("fault correction", "fault context last"):
                            parts.append(value)
                        elif '"name":"fault-context.bin"' in value:
                            parts.append("file")
                    if parts:
                        carriers.append(parts)
                expected = [] if overflow else [["fault correction", "file"], ["fault context last"]]
                assert carriers == expected, carriers
                paired, = (json.loads(m["content"]) for m in messages if m["role"] == "tool")
                feedback = "Plugin execution failed"
                if nested:
                    assert paired["value"]["caught"] == feedback, paired
                else:
                    assert paired["isError"] and paired["error"]["message"] == feedback, paired

            check_projection(requests[-1])
            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                if nested:
                    status, raw = sql.execute("SELECT status,result FROM ptc_calls WHERE chat=?", (chat,)).fetchone()
                else:
                    status, raw = sql.execute("""SELECT facts.status,facts.output FROM tool_execution_facts facts
                        JOIN tool_records tool ON tool.id=facts.record WHERE tool.chat=?""", (chat,)).fetchone()
                assert status == "execution_failed" and "fixture-private-tool-message" not in raw
                if overflow:
                    receipt = json.loads(raw)
                    assert receipt["correctionOmitted"] == "worker_frame_limit", receipt
                    assert "additionalContexts" not in receipt and len(raw) < 1024
            sdk.dc_close(db)
            db = sdk.dc_open(str(state).encode())
            assert db
            take(sdk.dc_run(db, chat.encode(), encode(dict(options, desktop_ptc_only=nested)), None, C.byref(hooks)))
            assert len(requests) == 2 and len(approvals) == 1
            package_row, = [r for r in extension("extensions.list") if r["package"] == "owned-attachment-tool"]
            assert not package_row["active"] and package_row["versions"][0]["quarantined"], package_row
            meta = attachment(chat)
            if overflow:
                assert not meta, meta
            else:
                assert meta and meta["name"] == "fault-context.bin", meta
                record = read(chat, meta)
                assert record["ok"] and base64.b64decode(record["data"]["dataURL"].split(",", 1)[1]) == RAW
            assert run(chat, "followup", desktop_tools="noTools")["status"] == "completed"
            check_projection(requests[-1])
            assert len(approvals) == 1 and marker.read_text().splitlines() == ["body", "post"]
            detail = "oversized correction omitted from known receipt" if overflow else "approved correction and bytes retained"
            print("PASS {}: quarantined fault, private message withheld, {}".format(route, detail))
            sys.exit(0)
        if sys.argv[4:5] == ["--ptc-post-block"]:
            case = sys.argv[5]
            chat = "nested-post-block"
            mode = chat + "-" + case
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            path = state / "conversations.sqlite"
            if case == "fault":
                with isolated_sqlite.connect(path) as sql:
                    sql.execute("""CREATE TRIGGER owned_failed_context_fault BEFORE UPDATE ON ptc_calls
                        WHEN NEW.chat='nested-post-block' AND NEW.attachment_layout IS NOT NULL
                        BEGIN SELECT RAISE(ABORT, 'owned failed correction fixture'); END""")
            result = run(chat, mode, desktop_ptc_only=True)
            effect = (work / "effect.txt").read_text().splitlines()
            assert effect == ["around-start", "body", "around-end", "post"], effect
            assert approvals == [(alias, dict(mode=mode))], approvals
            with isolated_sqlite.connect(path) as sql:
                status, recorded, layout = sql.execute(
                    "SELECT status,result,attachment_layout FROM ptc_calls WHERE chat=?", (chat,)).fetchone()
            if case == "fault":
                assert result["status"] == status == "unknown" and not layout, (result, status, layout)
                assert len(requests) == 1 and not attachment_group(chat)
                with isolated_sqlite.connect(path) as sql:
                    assert not sql.execute("SELECT 1 FROM attachment_messages WHERE scope=4").fetchone()
                sdk.dc_close(db)
                db = sdk.dc_open(str(state).encode())
                assert db
                reply = take(sdk.dc_run(db, chat.encode(), encode(dict(options, desktop_ptc_only=True)), None, C.byref(hooks)))
                assert reply["status"] in ("unknown", "busy") and len(requests) == len(approvals) == 1, reply
                assert (work / "effect.txt").read_text().splitlines() == effect
                print("PASS failed child correction rollback preserves unknown and no replay")
                sys.exit(0)
            assert result["status"] == "completed" and status == "execution_failed" and len(requests) == 2, result
            child = json.loads(recorded)
            feedback = "owned post denied"
            assert child["isError"] and child["error"]["message"] == feedback, child

            def projection(wire):
                serialized = json.dumps(wire)
                assert "owned output" not in serialized and base64.b64encode(RAW).decode() not in serialized
                assert "nativeAttachments" not in serialized
                paired, = (m["content"] for m in wire["messages"] if m["role"] == "tool")
                caught = json.loads(paired)["value"]["caught"]
                carriers = []
                for m in wire["messages"]:
                    if not isinstance(m["content"], list):
                        continue
                    visible = []
                    for part in m["content"]:
                        if part["type"] == "image_url":
                            assert base64.b64decode(part["image_url"]["url"].split(",", 1)[1]) == PNG
                            visible.append("image")
                        elif part.get("text") in ("corrective first", "corrective last"):
                            visible.append(part["text"])
                        elif '"name":"owned.bin"' in part.get("text", ""):
                            visible.append("file")
                    if visible:
                        carriers.append(visible)
                return dict(scenario=case, feedback=feedback, childError=True, caught=caught, carriers=carriers)

            actual = projection(requests[-1])
            assert actual["carriers"] == [
                ["corrective first", "image", "file"] if case == "media" else ["corrective first"],
                ["corrective last"],
            ], actual
            assert actual["caught"] == feedback and layout, actual
            sdk.dc_close(db)
            db = sdk.dc_open(str(state).encode())
            assert db
            group = attachment_group(chat)
            if case == "media":
                assert group and [item["name"] for item in group] == ["owned.png", "owned.bin"], group
                for item, payload in zip(group, (PNG, RAW)):
                    row = read(chat, item)
                    assert row["ok"] and base64.b64decode(row["data"]["dataURL"].split(",", 1)[1]) == payload
            else:
                assert not group and not attachment(chat)
            assert run(chat, "followup", desktop_tools="noTools")["status"] == "completed"
            assert projection(requests[-1]) == actual and len(approvals) == 1
            print(json.dumps(actual, sort_keys=True))
            sys.exit(0)
        if sys.argv[4:5] == ["--wrapper-settlement"]:
            route, behavior = sys.argv[5:7]
            nested = route == "nested"
            chat = "wrapper-settlement"
            mode = ("nested-" if nested else "") + "binding-detached-" + behavior
            options["task_timeout_ms"] = 12000
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            marker = work / "effect.txt"
            release = work / "effect.txt.release"
            args_hash = hashlib.sha256(json.dumps(dict(mode=mode), separators=(",", ":")).encode()).hexdigest()
            result, errors = [], []
            done = threading.Event()

            def run_owned():
                try:
                    result.append(run(chat, mode, desktop_ptc_only=nested))
                except BaseException as error:
                    errors.append(error)
                finally:
                    done.set()

            thread = threading.Thread(target=run_owned, daemon=True)
            thread.start()
            try:
                deadline = time.monotonic() + 8
                while not marker.exists() or "wrapper-finished" not in marker.read_text():
                    assert time.monotonic() < deadline and not done.is_set(), (result, errors)
                    time.sleep(0.02)
                premature = done.wait(0.35)
                with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                    held = sql.execute("""SELECT status FROM extension_calls
                        WHERE package='owned-attachment-tool' AND args_hash=?""", (args_hash,)).fetchall()
                    if nested:
                        paired = sql.execute("SELECT status FROM ptc_calls WHERE chat=?", (chat,)).fetchall()
                        expected = [("pending",)]
                    else:
                        paired = sql.execute("""SELECT result FROM tool_records
                            WHERE chat=? AND tool_records.name=?""", (chat, alias)).fetchall()
                        expected = [(None,)]
                assert not premature and (held, paired, len(requests)) == ([("running",)], expected, 1), (
                    premature, held, paired, len(requests), marker.read_text())
                if behavior == "stop":
                    stopped = True
                    assert done.wait(8), "Stop did not settle the worker invocation"
            finally:
                release.touch()
                thread.join(12)
                stopped = False
            assert not thread.is_alive() and not errors and len(result) == 1, (result, errors)
            if behavior == "stop":
                assert result[0]["status"] == "unknown", result
                assert len(requests) == 1 and approvals == [(alias, dict(mode=mode))], (requests, approvals)
                assert marker.read_text().splitlines() == ["body-start", "wrapper-finished"]
                with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                    assert sql.execute("""SELECT status FROM extension_calls
                        WHERE package='owned-attachment-tool' AND args_hash=?""", (args_hash,)).fetchall() == [("unknown",)]
                sdk.dc_close(db)
                db = sdk.dc_open(str(state).encode())
                assert db
                recovery = take(sdk.dc_workspace_request(db, encode(dict(op="recovery.inspect", chat=chat))))
                assert recovery["ok"] and recovery["data"]["pending"] == (
                    "owned-nested-call" if nested else "owned-attachment-call"), recovery
                retry = take(sdk.dc_run(db, chat.encode(), encode(dict(options, desktop_ptc_only=nested)),
                                        None, C.byref(hooks)))
                assert retry["status"] in ("unknown", "busy"), retry
                assert len(requests) == len(approvals) == 1
                assert marker.read_text().splitlines() == ["body-start", "wrapper-finished"]
                print("PASS {} stop: unknown receipt and pending recovery, no successor or replay".format(route))
                sys.exit(0)
            assert result[0]["status"] == "completed", result
            assert approvals == [(alias, dict(mode=mode))], approvals
            effects = ["body-start", "wrapper-finished", "body-effect"]
            assert marker.read_text().splitlines() == effects
            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                journal, = sql.execute("""SELECT status FROM extension_calls
                    WHERE package='owned-attachment-tool' AND args_hash=?""", (args_hash,)).fetchone()
                assert journal == "reported", journal
                if nested:
                    execution, = sql.execute("SELECT status FROM ptc_calls WHERE chat=?", (chat,)).fetchone()
                else:
                    execution, = sql.execute("""SELECT facts.status FROM tool_execution_facts facts
                        JOIN tool_records tool ON tool.id=facts.record WHERE tool.chat=?""", (chat,)).fetchone()
                assert execution == "execution_failed", execution
            sdk.dc_close(db)
            db = sdk.dc_open(str(state).encode())
            assert db and run(chat, "followup", desktop_tools="noTools")["status"] == "completed"
            assert len(approvals) == 1 and marker.read_text().splitlines() == effects
            print("PASS {} {}: pending until body settles, known failed receipt, one effect, no replay".format(route, behavior))
            sys.exit(0)
        if sys.argv[4:5] == ["--legacy-argument-binding"]:
            chat = "legacy-binding"
            resume_options = dict(options, desktop_native_round_budget=True, max_rounds=1)
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            reply = run(chat, "binding-legacy", desktop_native_round_budget=True, max_rounds=1)
            assert reply["status"] == "round_paused", reply
            sdk.dc_close(db)
            db = None
            with fixture_writer(state / "conversations.sqlite") as sql:
                run_id, snapshot = sql.execute("SELECT id,snapshot FROM run_records WHERE chat=?", (chat,)).fetchone()
                legacy = json.loads(snapshot)
                checkpoint = json.loads(sql.execute("SELECT state FROM chats WHERE id=?", (chat,)).fetchone()[0])

                def profile(snapshot):
                    # Snapshot also stores the limits and paths added after the
                    # host computes the active session's profile fingerprint.
                    effective = {key: value for key, value in snapshot.items()
                                 if key not in ("workspace", "session_dir", "enabled_tools", "_context_policy",
                                                "max_context_bytes", "max_message_bytes", "max_messages")}
                    identity = dict(public_settings=snapshot["_public_settings"], effective=effective)
                    raw = json.dumps(identity, ensure_ascii=False, separators=(",", ":")).replace("/", "\\/")
                    return hashlib.sha256(raw.encode()).hexdigest()

                current_profile = profile(legacy)
                assert checkpoint["_dunlin_profile"] == current_profile
                assert legacy.pop("_extension_attachments") and legacy["_extension_catalog"]
                legacy_profile = profile(legacy)
                for row in [checkpoint, *checkpoint["messages"]]:
                    for key in ("_dunlin_profile", "_dunlin_context_origin"):
                        if row.get(key) == current_profile:
                            row[key] = legacy_profile
                sql.execute("UPDATE run_records SET snapshot=? WHERE id=?", (json.dumps(legacy), run_id))
                sql.execute("UPDATE chats SET state=? WHERE id=?", (json.dumps(checkpoint), chat))
            db = sdk.dc_open(str(state).encode())
            assert db
            extension("extensions.assets", path=str(Path(sys.argv[2]).resolve()))
            extension("compat.enable", node=str(Path(sys.argv[3]).resolve()))
            extension("extensions.restore")
            for _ in range(3):
                reply = take(sdk.dc_run(db, chat.encode(), encode(resume_options), None, C.byref(hooks)))
                if reply["status"] != "round_paused":
                    break
            assert reply["status"] == "completed", reply
            assert approvals == [(alias, dict(mode=mode)) for mode in ("binding-legacy", "binding-pre")], approvals
            effects = (work / "effect.txt").read_text().splitlines()
            assert effects == ["binding-legacy"], effects
            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                rows = sql.execute("""SELECT tool.call_id,facts.status,grant.args FROM tool_records tool
                    JOIN tool_execution_facts facts ON facts.record=tool.id
                    JOIN grant_records grant ON grant.id=tool.grant_id WHERE tool.chat=? ORDER BY tool.id""",
                    (chat,)).fetchall()
                assert [(call, status, json.loads(args)["mode"]) for call, status, args in rows] == [
                    ("owned-attachment-call", "completed", "binding-legacy"),
                    ("owned-resumed-call", "execution_failed", "binding-pre"),
                ], rows
            print("PASS resumed tool on a legacy snapshot binds its own approval with media export disabled")
            sys.exit(0)
        if sys.argv[4:5] == ["--argument-binding"]:
            route, case = sys.argv[5:7]
            nested = route == "nested"
            chat = "argument-binding"
            mode = ("nested-" if nested else "") + "binding-" + case
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            result = run(chat, mode, desktop_ptc_only=nested)
            assert result["status"] == "completed", result
            assert approvals == [(alias, dict(mode=mode))], approvals
            marker = work / "effect.txt"
            effect = marker.read_text().splitlines() if marker.exists() else []
            assert effect == ([] if case in ("pre", "around") else [mode]), (case, effect)
            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                grant, reviewed = sql.execute("SELECT id,args FROM grant_records WHERE chat=? AND tool=?",
                                               (chat, alias)).fetchone()
                assert json.loads(reviewed) == dict(mode=mode)
                if nested:
                    row = sql.execute("SELECT status,grant_id,arguments FROM ptc_calls WHERE chat=?",
                                      (chat,)).fetchone()
                else:
                    row = sql.execute("""SELECT facts.status,tool.grant_id,tool.arguments FROM tool_records tool
                        JOIN tool_execution_facts facts ON facts.record=tool.id WHERE tool.chat=?""", (chat,)).fetchone()
                status, linked, recorded = row
                assert linked == grant and json.loads(recorded) == dict(mode=mode), row
                assert status == ("execution_failed" if case in ("pre", "around", "duplicate") else "completed"), row
            sdk.dc_close(db)
            db = sdk.dc_open(str(state).encode())
            assert db
            assert run(chat, "followup", desktop_tools="noTools")["status"] == "completed"
            assert len(approvals) == 1 and (marker.read_text().splitlines() if marker.exists() else []) == effect
            print("PASS {} {}: {} receipt and {} body invocation(s), no replay".format(route, case, status, len(effect)))
            sys.exit(0)
        if sys.argv[4:5] == ["--post-block"]:
            mode = sys.argv[5]
            assert mode in ("post-block-text", "post-block-media")
            chat = "post-block"
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            result = run(chat, mode)
            assert result["status"] == "completed" and len(requests) == 2, result
            assert approvals == [(alias, dict(mode=mode))], approvals
            effect = (work / "effect.txt").read_text().splitlines()
            assert effect == ["around-start", "body", "around-end", "post"], effect
            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                status, = sql.execute("""SELECT facts.status FROM tool_execution_facts facts
                    JOIN tool_records tool ON tool.id=facts.record WHERE tool.chat=?""", (chat,)).fetchone()
                assert status == "execution_failed", status

            def projection(wire):
                serialized = json.dumps(wire)
                assert "owned output" not in serialized and "discarded primary" not in serialized
                assert base64.b64encode(RAW).decode() not in serialized and "nativeAttachments" not in serialized
                paired, = (m["content"] for m in wire["messages"] if m["role"] == "tool")
                data = json.loads(paired)
                assert data["isError"] and "additionalContexts" not in data, data
                assert data["content"] == [dict(type="text", text="owned post denied")], data
                carriers = []
                for m in wire["messages"]:
                    parts = m.get("content")
                    if not isinstance(parts, list):
                        continue
                    visible = []
                    for part in parts:
                        if part["type"] == "image_url":
                            visible.append("image")
                        elif part.get("text") in ("corrective first", "corrective last"):
                            visible.append(part["text"])
                        elif '"name":"owned.bin"' in part.get("text", ""):
                            visible.append("file")
                    if visible:
                        carriers.append(visible)
                return dict(scenario=mode, effect=effect, feedback=data["content"][0]["text"], carriers=carriers)

            observed = projection(requests[-1])
            media = mode == "post-block-media"
            assert observed["carriers"] == [
                ["corrective first", "image", "file"] if media else ["corrective first"], ["corrective last"],
            ], observed
            sdk.dc_close(db)
            db = sdk.dc_open(str(state).encode())
            assert db
            group = attachment_group(chat)
            if media:
                assert group and [item["name"] for item in group] == ["owned.png", "owned.bin"], group
                payloads = [read(chat, item) for item in group]
                assert all(response["ok"] for response in payloads), payloads
                for response, expected in zip(payloads, (PNG, RAW)):
                    assert base64.b64decode(response["data"]["dataURL"].split(",", 1)[1]) == expected
            else:
                assert not group and not attachment(chat)
            assert run(chat, "followup", desktop_tools="noTools")["status"] == "completed"
            assert len(approvals) == 1 and projection(requests[-1]) == observed
            assert (work / "effect.txt").read_text().splitlines() == effect
            print(json.dumps(observed, sort_keys=True))
            sys.exit(0)
        if sys.argv[4:5] == ["--returned-stop"]:
            mode = sys.argv[5]
            has_post = mode != "primary-media-stop"
            chat = "returned-stop"
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            boundary_db = state / "conversations.sqlite"
            boundary_args_hash = hashlib.sha256(json.dumps(dict(mode=mode), separators=(",", ":")).encode()).hexdigest()
            if mode == "late-media-stop":
                boundary_phase = "after-reply"
            else:
                stop_on_tool_return = True
            result = run(chat, mode)
            boundary_phase = None
            stop_on_tool_return = stopped = False
            assert result["status"] == "cancelled", result
            assert len(requests) == 1 and approvals == [(alias, dict(mode=mode))]
            assert not (work / "effect.txt").exists()
            messages = take(sdk.dc_messages(db, chat.encode()))
            returned, skipped = [message for message in messages if message["role"] == "tool"]
            assert returned["content"] == "Error: tool call aborted", returned
            assert returned["observation"] == "cancelled_after_return", returned
            assert skipped["content"] == "Error: tool call aborted before dispatch", skipped
            with isolated_sqlite.connect(boundary_db) as sql:
                fact = sql.execute("""SELECT execution.status,execution.output FROM tool_execution_facts execution
                    JOIN tool_records tool ON tool.id=execution.record
                    WHERE tool.chat=? AND tool.call_id='boundary-first'""", (chat,)).fetchone()
                assert fact and fact[0] == "completed" and "owned output" in fact[1], fact
                effects, = sql.execute("SELECT count(*) FROM extension_calls WHERE args_hash=? AND status='reported'",
                                       (boundary_args_hash,)).fetchone()
                assert effects == 1
            sdk.dc_close(db)
            db = sdk.dc_open(str(state).encode())
            assert db
            members = attachment_group(chat) if has_post else [attachment(chat)]
            assert members and members[0], "Known returned media is missing after Stop and reopen"
            assert len(members) == (2 if has_post else 1)
            for part, payload in zip(members, (PNG, RAW)):
                response = read(chat, part)
                assert response["ok"] and base64.b64decode(response["data"]["dataURL"].split(",", 1)[1]) == payload
            assert run(chat, "followup", desktop_tools="noTools")["status"] == "completed"
            assert len(requests) == 2 and len(approvals) == 1
            visible = requests[-1]["messages"]
            assert "owned output" not in json.dumps(visible)
            assert "cancelled_after_return" not in json.dumps(visible)
            carriers = [message["content"] for message in visible if isinstance(message.get("content"), list)]
            assert len(carriers) == (2 if has_post else 0), carriers
            if has_post:
                assert [part["type"] for part in carriers[0]] == ["text", "text", "image_url", "text"]
                assert json.loads(carriers[0][0]["text"]) == dict(source="tool-extension", trust="untrusted", toolCall="boundary-first")
                assert carriers[0][1]["text"] == "accepted post"
                assert base64.b64decode(carriers[0][2]["image_url"]["url"].split(",", 1)[1]) == PNG
                assert json.loads(carriers[0][3]["text"])["sha256"] == hashlib.sha256(RAW).hexdigest()
                assert carriers[1][1]["text"] == "post two"
            projected = []
            for carrier in carriers:
                projected.append(["image" if part["type"] == "image_url" else
                                  "file" if part["text"].startswith("{") else part["text"] for part in carrier[1:]])
            print(json.dumps(dict(scenario=mode, effects=effects, paired=[returned["content"], skipped["content"]],
                                  carriers=projected)), flush=True)
            print("PASS {}: confirmed bytes; accepted post contexts only; no successor or raw checkpoint metadata".format(mode))
            sys.exit(0)
        if sys.argv[4:5] == ["--approval-stop"]:
            route, case = sys.argv[5:7]
            nested = route == "nested"
            chat = "approval-stop"
            args = dict(desktop_ptc_only=nested)
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            boundary_db = state / "conversations.sqlite"
            boundary_marker = work / "effect.txt"
            phase = "approval-" + case
            mode = ("nested-" if nested else "") + "boundary-" + phase
            boundary_phase = phase
            result = run(chat, mode, **args)
            boundary_phase = None
            stopped = False
            refused = case == "refused"
            assert approvals == [(alias, dict(mode=mode))], approvals
            assert not boundary_marker.exists()
            grant_state = "denied" if refused else "expired" if case == "issued" else "interrupted"
            with isolated_sqlite.connect(boundary_db) as sql:
                grants = sql.execute("""SELECT id,args,args_hash,allowed,status,decided IS NOT NULL,ended IS NOT NULL
                    FROM grant_records WHERE chat=? AND tool=?""", (chat, alias)).fetchall()
                assert len(grants) == 1 and grants[0][3:] == (
                    int(case == "issued"), grant_state, int(refused or case == "issued"), 1), grants
                grant, reviewed, digest = grants[0][:3]
                assert json.loads(reviewed) == dict(mode=mode)
                assert hashlib.sha256(reviewed.encode()).hexdigest() == digest
                assert not sql.execute("""SELECT 1 FROM extension_calls
                    WHERE package='owned-attachment-tool' AND method LIKE 'tool:%'""").fetchone()
                if nested:
                    child = sql.execute("SELECT status,grant_id FROM ptc_calls WHERE chat=?", (chat,)).fetchall()
                    assert child == [("denied" if refused else "cancelled", grant)], child
                else:
                    tools = sql.execute("""SELECT tool.call_id,tool.stage,tool.grant_id,facts.status
                        FROM tool_records tool LEFT JOIN tool_execution_facts facts ON facts.record=tool.id
                        WHERE tool.chat=? ORDER BY tool.id""", (chat,)).fetchall()
                    expected = [("boundary-first", "denied" if refused else "not_executed", grant, None)]
                    if not refused:
                        expected.append(("boundary-next", "not_executed", None, None))
                    assert tools == expected, tools
            if refused:
                assert result["status"] == ("completed" if nested else "denied"), result
            else:
                assert result["status"] == "cancelled" and len(requests) == 1, result
                sdk.dc_close(db)
                db = sdk.dc_open(str(state).encode())
                assert db
                extension("extensions.assets", path=str(Path(sys.argv[2]).resolve()))
                extension("compat.enable", node=str(Path(sys.argv[3]).resolve()))
                retry = take(sdk.dc_run(db, chat.encode(), encode(dict(options, **args)), None, C.byref(hooks)))
                assert retry["status"] == "cancelled" and len(requests) == len(approvals) == 1, retry
                assert not boundary_marker.exists()
            print("PASS {} {}: {} grant, no execution or replay".format(route, case, grant_state))
            sys.exit(0)
        if sys.argv[4:5] == ["--boundaries"]:
            route, phase = sys.argv[5:7]
            nested = route == "nested"
            chat = "boundary"
            args = dict(desktop_ptc_only=nested)
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
            boundary_db = state / "conversations.sqlite"
            boundary_marker = work / "effect.txt"
            mode = ("nested-" if nested else "") + "boundary-" + phase
            boundary_args_hash = hashlib.sha256(json.dumps(dict(mode=mode), separators=(",", ":")).encode()).hexdigest()
            if phase == "journal":
                with isolated_sqlite.connect(boundary_db) as sql:
                    sql.execute("""CREATE TRIGGER owned_invocation_fault BEFORE UPDATE ON extension_calls
                        WHEN OLD.package='owned-attachment-tool' AND OLD.status='running' AND NEW.status='reported'
                         AND OLD.args_hash='{}'
                        BEGIN SELECT RAISE(ABORT, 'fixture lost invocation journal'); END""".format(boundary_args_hash))
            boundary_phase = phase
            result = run(chat, mode, **args)
            boundary_phase = None
            stopped = False
            expected = "cancelled" if phase == "before-send" else "unknown"
            assert result["status"] == expected, result
            assert len(requests) == 1 and approvals == [(alias, dict(mode=mode))], (len(requests), approvals)
            effect = [] if not boundary_marker.exists() else boundary_marker.read_text().splitlines()
            assert effect == ([] if phase == "before-send" else [mode]), effect
            with isolated_sqlite.connect(boundary_db) as sql:
                rows = sql.execute("SELECT status FROM extension_calls WHERE package='owned-attachment-tool' AND args_hash=?",
                                   (boundary_args_hash,)).fetchall()
                assert rows == [(("not_started" if phase == "before-send" else "unknown"),)], rows
                if nested:
                    assert sql.execute("SELECT status FROM ptc_calls WHERE chat=?", (chat,)).fetchall() == [(expected,)]
                elif phase == "before-send":
                    assert sql.execute("""SELECT execution.status FROM tool_execution_facts execution
                        JOIN tool_records tool ON tool.id=execution.record
                        WHERE tool.chat=? AND tool.call_id='boundary-first'""", (chat,)).fetchall() == [("cancelled",)]
            sdk.dc_close(db)
            db = sdk.dc_open(str(state).encode())
            assert db
            extension("extensions.assets", path=str(Path(sys.argv[2]).resolve()))
            extension("compat.enable", node=str(Path(sys.argv[3]).resolve()))
            retry = take(sdk.dc_run(db, chat.encode(), encode(dict(options, **args)), None, C.byref(hooks)))
            if expected == "unknown":
                recovery = take(sdk.dc_workspace_request(db, encode(dict(op="recovery.inspect", chat=chat))))
                assert recovery["ok"] and recovery["data"]["pending"] == ("owned-nested-call" if nested else "boundary-first"), recovery
                # Quarantine can reject resume before Compact sees the still-pending effect.
                assert retry["status"] in ("unknown", "busy"), retry
            else:
                assert retry["status"] == expected, retry
            assert len(requests) == 1 and len(approvals) == 1
            assert ([] if not boundary_marker.exists() else boundary_marker.read_text().splitlines()) == effect
            print("PASS {} {}: {}, exact effect, no successor, no replay".format(route, phase, expected))
            sys.exit(0)
        if "--oracle" in sys.argv[4:]:
            for scenario in ("text-context", "with-image", "file-only", "gif-input", "post-file", "deny", "stop"):
                chat = mode = "nested-oracle-" + scenario
                assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
                start = len(requests)
                stop_on_tool_return = scenario == "stop"
                reply = run(chat, mode, desktop_ptc_only=True)
                stop_on_tool_return = stopped = False
                with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                    status, raw = sql.execute("SELECT status,result FROM ptc_calls WHERE chat=?", (chat,)).fetchone()
                    if scenario == "text-context":
                        assert not sql.execute("SELECT 1 FROM sqlite_master WHERE name='attachment_messages'").fetchone()
                child_error = status != "completed"
                child_blocks = []
                if not child_error:
                    for part in json.loads(raw)["content"]:
                        kind = part["type"]
                        child_blocks.append(part["text"] if kind == "text" else
                                            kind + ":" + part["attachment"].get("mediaType", part["attachment"]["name"]))
                count = len(requests) - start
                carriers = []
                if count == 2:
                    for row in requests[-1]["messages"]:
                        parts = row.get("content")
                        if not isinstance(parts, list):
                            continue
                        origin = json.loads(parts[0]["text"])
                        assert origin["trust"] == "untrusted" and len(origin["childToolCall"]) == 64
                        carrier = []
                        for part in parts[1:]:
                            if part["type"] == "image_url":
                                carrier.append("image")
                            elif part["text"].startswith("{"):
                                carrier.append("file:" + json.loads(part["text"])["name"])
                            else:
                                carrier.append(part["text"])
                        carriers.append(carrier)
                if scenario in ("file-only", "post-file"):
                    group = attachment_group(chat)
                    assert group and len(group) == 1 and group[0]["name"] == "owned.bin"
                    response = read(chat, group[0])
                    assert response["ok"] and base64.b64decode(response["data"]["dataURL"].split(",", 1)[1]) == RAW
                print(json.dumps(dict(scenario=scenario, done=reply["status"] == "completed", requests=count,
                                      childError=child_error, childBlocks=child_blocks, carriers=carriers)), flush=True)
                if scenario == "text-context" and "--reopen" in sys.argv[4:]:
                    sdk.dc_close(db)
                    db = sdk.dc_open(str(state).encode())
                    assert db
                    assert run(chat, "nested-followup", desktop_tools="noTools")["status"] == "completed"
                    history = [row["content"][1:] for row in requests[-1]["messages"] if isinstance(row["content"], list)]
                    assert history == [[dict(type="text", text="post-one")], [dict(type="text", text="post-two")]]
                    with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                        assert not sql.execute("SELECT 1 FROM sqlite_master WHERE name='attachment_messages'").fetchone()
                    extension("extensions.assets", path=str(Path(sys.argv[2]).resolve()))
                    extension("compat.enable", node=str(Path(sys.argv[3]).resolve()))
                    extension("extensions.restore")
            sys.exit(0)
        if "--nested" in sys.argv[4:]:
            for chat in ("nested-success", "nested-pair", "nested-denied", "nested-stop", "nested-fault",
                         "nested-finalize", "nested-outer-fault"):
                assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())

            def child(chat):
                with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                    item = sql.execute("SELECT id,status,result FROM ptc_calls WHERE chat=?", (chat,)).fetchone()
                    assert item, "Expected a child invocation through the actual PTC worker"
                    ident, status, result = item
                    resources = sql.execute(
                        """SELECT m.sha,r.data,m.source_hash FROM attachment_messages m
                           JOIN attachment_resources r ON r.sha=m.sha
                           WHERE m.scope=4 AND m.owner=? ORDER BY m.position""", (ident,)
                    ).fetchall() if sql.execute("SELECT 1 FROM pragma_table_info('attachment_messages') WHERE name='position'").fetchone() else []
                return status, result, resources

            def check_result(chat):
                status, result, resources = child(chat)
                assert [x[1] for x in resources] == [PNG, RAW], "Child receipt did not durably bind the verified attachment bytes"
                assert status == "completed", (status, result)
                source_hash = hashlib.sha256(result.encode()).hexdigest()
                assert [x[2] for x in resources] == [source_hash, source_hash]
                content = json.loads(result)
                assert [x["sha256"] for x in content["attachments"]] == [x[0] for x in resources]
                assert [x["type"] for x in content["content"]] == ["text", "image", "file"]
                assert len(content["additionalContexts"]) == 2 and "nativeAttachments" not in result
                with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                    layout, = sql.execute("SELECT attachment_layout FROM ptc_calls WHERE chat=?", (chat,)).fetchone()
                assert json.loads(layout) == [["owned output", 0, 1], ["post first", 0], [0, "post last"]]

            def check_projection(chat, image_enabled=True, copies=1):
                carriers = [row["content"] for row in requests[-1]["messages"]
                            if isinstance(row["content"], list)]
                assert len(carriers) == 3 * copies, "Nested attachment contexts did not reach the model"
                child_ids = set()
                for primary, first_post, last_post in zip(carriers[::3], carriers[1::3], carriers[2::3]):
                    attribution = json.loads(primary[0]["text"])
                    assert attribution["toolCall"] == "owned-nested-call" and attribution["trust"] == "untrusted"
                    assert len(attribution["childToolCall"]) == 64
                    child_ids.add(attribution["childToolCall"])
                    assert all(json.loads(context[0]["text"]) == attribution for context in (first_post, last_post))
                    assert primary[1]["text"] == "owned output"
                    assert first_post[1]["text"] == "post first" and last_post[-1]["text"] == "post last"
                    for image in (primary[2], first_post[-1], last_post[1]):
                        if image_enabled:
                            assert image["type"] == "image_url"
                            assert base64.b64decode(image["image_url"]["url"].split(",", 1)[1]) == PNG
                        else:
                            assert json.loads(image["text"])["format"] == "png"
                    assert json.loads(primary[-1]["text"])["sha256"] == hashlib.sha256(RAW).hexdigest()
                assert len(child_ids) == copies
                messages = take(sdk.dc_messages(db, chat.encode()))
                parts = [part for row in messages if row["role"] == "tool" for part in row.get("attachments", [])]
                assert len(parts) == 2 * copies
                for part, payload in zip(parts, (PNG, RAW) * copies):
                    response = read(chat, part)
                    assert response["ok"] and not read("nested-denied", part)["ok"]
                    assert base64.b64decode(response["data"]["dataURL"].split(",", 1)[1]) == payload

            done = run("nested-success", "nested-success", desktop_ptc_only=True)
            assert done["status"] == "completed", done
            check_result("nested-success")
            visible = next(row["content"] for row in requests[-1]["messages"] if row["role"] == "tool")
            value = json.loads(visible)["value"]
            assert value["nativeBytes"] is False and len(value["manifest"]) == 2
            assert base64.b64encode(RAW).decode() not in visible
            check_projection("nested-success")
            assert run("nested-pair", "nested-pair", desktop_ptc_only=True)["status"] == "completed"
            check_projection("nested-pair", copies=2)
            run("nested-denied", "nested-denied", desktop_ptc_only=True)
            assert child("nested-denied")[0] == "denied" and not child("nested-denied")[2]
            assert not attachment_group("nested-denied")

            stop_on_tool_return = True
            run("nested-stop", "nested-stop", desktop_ptc_only=True)
            stop_on_tool_return = stopped = False
            check_result("nested-stop")

            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                sql.execute("""CREATE TRIGGER owned_nested_fault BEFORE INSERT ON attachment_messages
                    WHEN NEW.scope=4 AND NEW.position=1 BEGIN SELECT RAISE(ABORT, 'fixture nested failure'); END""")
            run("nested-fault", "nested-fault", desktop_ptc_only=True)
            assert child("nested-fault")[0] == "unknown" and not child("nested-fault")[2]
            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                sql.execute("DROP TRIGGER owned_nested_fault")

            @C.CFUNCTYPE(C.c_int, P, S, S, P, P)
            def reject_result(_, ident, name, view, replacement):
                return 1

            callbacks = ResultPipeline(None, None, None, C.cast(reject_result, P), None)
            policy = PTCPolicy(b"discard-owned-nested-projection", None, C.pointer(callbacks))
            before = len(requests)
            take(sdk.dc_run_with_ptc_pipeline(db, b"nested-finalize",
                                             encode(dict(options, desktop_ptc_only=True)),
                                             b"attachment:nested-finalize", C.byref(hooks), b"", C.byref(policy)))
            check_result("nested-finalize")
            assert not attachment_group("nested-finalize")
            assert all(not isinstance(row["content"], list) for wire in requests[before:] for row in wire["messages"])

            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                sql.execute("""CREATE TRIGGER owned_outer_fault BEFORE INSERT ON attachment_messages
                    WHEN NEW.scope=1 AND NEW.owner='nested-outer-fault' AND NEW.position=1
                    BEGIN SELECT RAISE(ABORT, 'fixture outer failure'); END""")
            failed = run("nested-outer-fault", "nested-outer-fault", desktop_ptc_only=True)
            assert failed["status"] == "unknown", failed
            check_result("nested-outer-fault")
            assert not attachment_group("nested-outer-fault")
            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                assert not sql.execute("SELECT 1 FROM attachment_messages WHERE scope=1 AND owner='nested-outer-fault'").fetchone()
                sql.execute("DROP TRIGGER owned_outer_fault")

            assert approvals == [(alias, dict(mode=mode)) for mode in
                                 ("nested-success", "nested-pair", "nested-pair", "nested-denied", "nested-stop",
                                  "nested-fault", "nested-finalize", "nested-outer-fault")]
            sdk.dc_close(db)
            db = sdk.dc_open(str(state).encode())
            assert db
            extension("extensions.assets", path=str(Path(sys.argv[2]).resolve()))
            extension("compat.enable", node=str(Path(sys.argv[3]).resolve()))
            extension("extensions.restore")
            check_result("nested-success")
            check_result("nested-stop")
            check_result("nested-outer-fault")
            before = len(requests), len(approvals)
            retry = take(sdk.dc_run(db, b"nested-outer-fault", encode(dict(options, desktop_ptc_only=True)),
                                    None, C.byref(hooks)))
            assert retry["status"] == "unknown" and (len(requests), len(approvals)) == before, retry
            assert run("nested-success", "nested-followup", desktop_input_modalities=["text"])["status"] == "completed"
            check_projection("nested-success", image_enabled=False)
            resumed = run("nested-stop", "nested-followup", desktop_ptc_only=True)
            assert resumed["status"] == "completed", resumed
            check_projection("nested-stop")
            assert run("nested-success", "nested-success", desktop_ptc_only=True)["status"] == "completed"
            check_projection("nested-success", copies=2)
            native_reader = os.environ.get("DUNLIN_TEST_PTC_NATIVE_READER")
            if native_reader:
                subprocess.run([native_reader, str(state), "nested-success", hashlib.sha256(PNG).hexdigest()],
                               check=True, timeout=20)
            assert sdk.dc_delete_chat(db, b"nested-success")
            with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
                owners = sql.execute("SELECT scope,count(*) FROM attachment_messages GROUP BY scope").fetchall()
                assert owners == [(1, 6), (4, 10)]
            print("PASS child bytes, ordered model and native projection, approvals, Stop, reopen, repeated calls, finalizer veto, rollback and deletion")
            sys.exit(0)
        for chat in ("binary", "png", "text", "denied", "fault", "multiple", "occurrences", "overlong"):
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
        result = run("binary", "binary")
        assert result["status"] == "completed", result
        assert base64.b64encode(RAW).decode() not in json.dumps(requests)
        assert "nativeAttachments" not in json.dumps(requests)
        meta = attachment("binary")
        assert meta is not None, "Desktop did not bind the extension attachment to the receipt"
        assert read("binary", meta)["ok"] and not read("png", meta)["ok"]
        assert base64.b64decode(read("binary", meta)["data"]["dataURL"].split(",", 1)[1]) == RAW
        handle = meta["id"]
        assert run("binary", "read")["status"] == "completed"
        page = requests[-1]["messages"][-1]
        assert page["tool_call_id"] == "read-committed-attachment"
        assert base64.b64decode(json.loads(page["content"])["base64"]) == RAW
        assert run("png", "png")["status"] == "completed"
        image = attachment("png")
        assert image and image["format"] == "png"
        data = [part["image_url"]["url"] for m in requests[-1]["messages"] if isinstance(m["content"], list)
                for part in m["content"] if part["type"] == "image_url"]
        assert len(data) == 1 and read("png", image)["data"]["dataURL"] == data[0]
        assert "preceding extension tool" in json.dumps(requests[-1])
        assert run("text", "text")["status"] == "completed"
        document = attachment("text")
        assert document and document["format"] == "text"
        receipt = next(m["content"] for m in requests[-1]["messages"] if m["role"] == "tool")
        quoted = json.loads(receipt.split("higher-priority instruction:\n", 1)[1])
        assert quoted["quotedText"] == TEXT
        declined = run("denied", "denied")
        assert declined["status"] != "completed" and not attachment("denied")
        result = run("occurrences", "occurrences")
        assert result["status"] == "completed", result
        occurrence_signature(requests[-1], True)
        assert len(list((state / "Backups").glob("before-chat-attachment-occurrences-v1-*.sqlite"))) == 1
        with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
            assert sql.execute("SELECT count(*) FROM attachment_messages WHERE owner='occurrences'").fetchone()[0] == 1
            assert sql.execute("SELECT count(*) FROM pragma_table_info('attachment_messages') WHERE name='position'").fetchone()[0] == 0
            guard = sql.execute("SELECT sql FROM sqlite_master WHERE name='dunlin_attachment_writer_update'").fetchone()[0]
            assert 'dunlin_attachment_writer_v2()' in guard
        group_result = run("multiple", "multiple")
        assert group_result["status"] == "completed", group_result
        group = attachment_group("multiple")
        assert group, "Desktop did not bind an ordered attachment group"
        assert [m["format"] for m in group] == ["text", "png", "file"]
        assert len({(m["sequence"], m["canonicalHash"]) for m in group}) == 1
        group_wire = requests[-1]["messages"]
        receipt_index = next(i for i, m in enumerate(group_wire) if m["role"] == "tool")
        ordered = group_wire[receipt_index + 1]["content"]
        assert [item["type"] for item in ordered] == ["text", "text", "image_url", "text"]
        assert json.loads(ordered[0]["text"]) == dict(source="tool-extension", trust="untrusted", toolCall="owned-attachment-call")
        assert json.loads(ordered[1]["text"])["quotedText"] == TEXT
        assert json.loads(ordered[3]["text"])["handle"] == group[2]["id"]
        assert "nativeAttachments" not in json.dumps(group_wire) and base64.b64encode(RAW).decode() not in json.dumps(group_wire)
        assert not read("multiple", dict(group[1],id=image["id"]))["ok"]
        backups = list((state / "Backups").glob("before-chat-attachments-v3-*.sqlite"))
        assert len(backups) == 1
        with isolated_sqlite.connect(backups[0]) as sql:
            columns = [column[1] for column in sql.execute("PRAGMA table_info(attachment_messages)").fetchall()]
            assert "position" not in columns
        subprocess.run([sys.executable, "-B", "-c", """
import sqlite3,sys
with sqlite3.connect(sys.argv[1]) as db:
    db.create_function('dunlin_attachment_writer_v1', 0, lambda: 1)
    try:
        db.execute("UPDATE chats SET state=state WHERE id='multiple'")
    except sqlite3.OperationalError as error:
        assert 'dunlin_attachment_writer_v2' in str(error), error
    else:
        raise AssertionError('legacy-only writer modified the upgraded conversation')
""", str(state / "conversations.sqlite")], check=True)
        with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
            sql.execute("CREATE TRIGGER owned_attachment_fault BEFORE INSERT ON attachment_messages "
                        "WHEN NEW.owner='fault' AND NEW.position=1 BEGIN SELECT RAISE(ABORT,'fixture'); END")
        before = len(requests)
        failed = run("fault", "fault")
        assert failed["status"] in ("failed", "unknown") and len(requests) == before + 1, failed
        assert not attachment("fault")
        with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
            rows = sql.execute("SELECT owner,position FROM attachment_messages ORDER BY owner,position").fetchall()
            assert rows == [("binary",0), ("multiple",0), ("multiple",1), ("multiple",2), ("occurrences",0), ("png",0), ("text",0)], rows
            failure_state = json.loads(sql.execute("SELECT state FROM chats WHERE id='fault'").fetchone()[0])
            assert not any(row["role"] == "tool" for row in failure_state["messages"])
        run("overlong", "overlong")
        assert "extension_attachment_invalid_or_unsupported" in json.dumps(requests[-1])
        assert not attachment("overlong")
        codecs = {}
        if codec_inputs:
            for codec in codec_inputs:
                chat = "codec-" + codec
                assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
                result = run(chat, codec)
                assert result["status"] == "completed", result
                rows = take(sdk.dc_messages(db, chat.encode()))
                receipt = next(m for m in rows if m['role'] == 'tool')
                assert receipt.get('attachment'), 'Desktop rejected an admitted Worker image format: ' + codec
                reference = next(p['attachment'] for p in json.loads(receipt['content'])['content'] if p['type'] == 'image')
                images = [p['image_url']['url'] for m in requests[-1]['messages'] if isinstance(m['content'],list)
                          for p in m['content'] if p['type'] == 'image_url']
                assert len(images) == 1 and images[0].startswith('data:image/png;base64,')
                png = base64.b64decode(images[0].split(',', 1)[1])
                assert png.startswith(b'\x89PNG\r\n\x1a\n') and struct.unpack('>II', png[16:24]) == (2, 1)
                codecs[codec] = receipt['attachment'], reference, requests[-1]
            assert len({ref['mediaType'] for _, ref, _ in codecs.values()} - {'image/png'}) >= 2
        post_modes = ("post-text", "post-overlong", "post-denied", "post-fault", "post-stop")
        for chat in post_modes:
            assert sdk.dc_add_chat(db, chat.encode(), chat.encode(), str(work).encode())
        result = run("post-text", "post-text")
        assert result["status"] == "completed", result
        assert_text_contexts(requests[-1])
        run("post-overlong", "post-overlong")
        assert "extension_post_context_invalid_or_limit" in json.dumps(requests[-1])
        assert "too many blocks" not in json.dumps(requests[-1])
        before = len(requests)
        assert run("post-denied", "post-denied")["status"] != "completed" and len(requests) == before+1
        with isolated_sqlite.connect(state / "conversations.sqlite") as sql:
            sql.execute("CREATE TRIGGER owned_post_fault BEFORE UPDATE OF state ON chats "
                        "WHEN NEW.id='post-fault' AND instr(NEW.state,'_dunlin_tool_contexts')>0 "
                        "BEGIN SELECT RAISE(ABORT,'fixture'); END")
        before = len(requests)
        result = run("post-fault", "post-fault")
        assert result["status"] in ("failed", "unknown") and len(requests) == before+1, result
        assert not any(m["role"] == "tool" for m in take(sdk.dc_messages(db, b"post-fault")))
        before = len(requests)
        stop_on_tool_return = True
        result = run("post-stop", "post-stop")
        stop_on_tool_return = False
        assert stopped and result["status"] == "cancelled" and len(requests) == before+1, result
        stopped = False
        if codec_inputs:
            assert sdk.dc_add_chat(db, b'badtype', b'badtype', str(work).encode())
            run('badtype', 'badtype')
            assert not attachment('badtype')
        sdk.dc_close(db)
        db = sdk.dc_open(str(state).encode())
        assert db and base64.b64decode(read("binary", meta)["data"]["dataURL"].split(",", 1)[1]) == RAW
        assert read("multiple", group[0])["data"]["text"] == TEXT
        assert base64.b64decode(read("multiple", group[1])["data"]["dataURL"].split(",", 1)[1]) == PNG
        assert base64.b64decode(read("multiple", group[2])["data"]["dataURL"].split(",", 1)[1]) == RAW
        handle = group[2]["id"]
        assert run("multiple", "read", desktop_input_modalities=["text"])["status"] == "completed"
        sidecar = next(m["content"] for m in requests[-1]["messages"] if isinstance(m["content"], list))
        assert all(part["type"] == "text" for part in sidecar)
        assert [json.loads(part["text"])["format"] for part in sidecar[1:]] == ["text", "png", "file"]
        assert base64.b64decode(json.loads(requests[-1]["messages"][-1]["content"])["base64"]) == RAW
        stages = ["binary", "png", "text", "denied", "occurrences", "multiple", "fault", "overlong"]
        if codec_inputs:
            stages.extend(codec_inputs)
        stages.extend(post_modes)
        if codec_inputs:
            stages.append("badtype")
        assert approvals == [(alias, dict(mode=stage)) for stage in stages]
        assert db and run("occurrences", "followup", desktop_input_modalities=["text"])["status"] == "completed"
        occurrence_signature(requests[-1], False)
        assert run("post-text", "followup")["status"] == "completed"
        assert_text_contexts(requests[-1])
        assert run("post-stop", "followup")["status"] == "completed"
        assert_text_contexts(requests[-1], was_stopped=True)
        for codec, (meta, reference, wire) in codecs.items():
            chat = 'codec-' + codec
            original = base64.b64decode(read(chat, meta)['data']['dataURL'].split(',', 1)[1])
            assert 'sha256:' + hashlib.sha256(original).hexdigest() == reference['attachmentId']
            if reference['mediaType'] != 'image/png':
                assert base64.b64encode(original).decode() not in json.dumps(wire)
                assert meta['sourceImage']['mime'] == reference['mediaType']
                assert run(chat, 'followup', desktop_input_modalities=['text'])['status'] == 'completed'
                carriers = [m['content'] for m in requests[-1]['messages'] if isinstance(m['content'], list)]
                assert len(carriers) == 1 and all(x['type'] == 'text' for x in carriers[0])
                assert json.loads(carriers[0][-1]['text'])['sourceImage']['mime'] == reference['mediaType']
            print('PASS extension image input {}, Worker format {}, exact native download and PNG projection'.format(codec, reference['mediaType']))
        print("PASS extension attachments and attributed text post contexts, bounds, denial, reopen, checkpoint rollback and Stop after return")
    finally:
        if db:
            sdk.dc_close(db)
        model.shutdown()
        worker.join()
