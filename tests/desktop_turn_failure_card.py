#!/usr/bin/env python3
"""Compile an independent C host for the production chat.outcomes projection.

Only host eligibility facts are injected. SQLite, JSON parsing, receipt queries,
presentation and projection are production code. No UI, model or user state.
The caller owns the output directory and retains/cleans its evidence.
"""
import argparse
import hashlib
import json
from pathlib import Path
import platform
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
HOST = r'''
#define _POSIX_C_SOURCE 200809L
#include "desktop/turn_feedback.h"
#include "dunlin/compact/json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static struct json_object *facts;
static struct json_object *get(struct json_object *o,const char *k){struct json_object *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
#ifndef DC_CARD_NATIVE_LIBRARY
static int flag(const char *k,int fallback){struct json_object *v=get(facts,k);return v?json_object_get_boolean(v):fallback;}
int dc_chat_foreground_turn(dc_store *s,const char *c,struct json_object *v){(void)s;(void)c;(void)v;return flag("foreground",1);}
int dc_chat_settled_receipts(dc_store *s,const char *c,struct json_object *v){(void)s;(void)c;(void)v;return flag("settled",1);}
int dc_chat_recovery_receipts_blocked(dc_store *s,const char *c,struct json_object *v){(void)s;(void)c;(void)v;return flag("blocked",0);}
int dc_chat_retryable_input(dc_store *s,const char *c,struct json_object *v){(void)s;(void)c;(void)v;return flag("retryable",0);}
#ifdef __APPLE__
int dc_chat_open_batch_receipts(dc_store *s,const char *c,struct json_object *v){(void)s;(void)c;(void)v;return 0;}
#endif
#endif
static void check(int ok){if(!ok){fputs("host fixture setup failed\n",stderr);exit(2);}}
int main(void){
 char *line=NULL;size_t cap=0;ssize_t n=getline(&line,&cap,stdin);check(n>0);
 struct json_object *input=dunlin_json_parse(line,(size_t)n);free(line);check(input!=NULL);
 facts=get(input,"facts");dc_store store={0};check(sqlite3_open(":memory:",&store.db)==SQLITE_OK);
 check(sqlite3_exec(store.db,
  "CREATE TABLE chats(id TEXT,state TEXT);"
  "CREATE TABLE tool_records(id INTEGER PRIMARY KEY,chat TEXT,run TEXT,proposal INTEGER,call_id TEXT,name TEXT,arguments TEXT,result TEXT,result_sequence INTEGER,stage TEXT,outcome TEXT);"
  "CREATE TABLE run_records(id TEXT,chat TEXT,status TEXT,finished INTEGER);"
  "CREATE TABLE conversation_events(id INTEGER PRIMARY KEY,chat TEXT,run TEXT,type TEXT,body TEXT);",NULL,NULL,NULL)==SQLITE_OK);
 sqlite3_stmt *q=NULL;check(sqlite3_prepare_v2(store.db,"INSERT INTO chats VALUES('owned',?)",-1,&q,NULL)==SQLITE_OK);
 sqlite3_bind_text(q,1,json_object_to_json_string_ext(get(input,"state"),JSON_C_TO_STRING_PLAIN),-1,SQLITE_TRANSIENT);
 check(sqlite3_step(q)==SQLITE_DONE);sqlite3_finalize(q);
 check(sqlite3_prepare_v2(store.db,"INSERT INTO tool_records(chat,run,proposal,call_id,name,arguments,result,result_sequence,stage,outcome) VALUES('owned',?,?,?,?,?,?,?,?,?)",-1,&q,NULL)==SQLITE_OK);
 const char *keys[]={"run","proposal","call_id","name","arguments","result","result_sequence","stage","outcome"};
 struct json_object *tools=get(input,"tools");
 for(size_t i=0;i<json_object_array_length(tools);i++){
  struct json_object *t=json_object_array_get_idx(tools,i);
  for(int k=0;k<9;k++){
   struct json_object *v=get(t,keys[k]);
   if(!v)sqlite3_bind_null(q,k+1);
   else if(k==1||k==6)sqlite3_bind_int64(q,k+1,json_object_get_int64(v));
   else sqlite3_bind_text(q,k+1,json_object_get_string(v),-1,SQLITE_TRANSIENT);
  }
  check(sqlite3_step(q)==SQLITE_DONE);sqlite3_reset(q);sqlite3_clear_bindings(q);
 }
 sqlite3_finalize(q);
 check(sqlite3_prepare_v2(store.db,"INSERT INTO run_records(id,chat,status) VALUES('run','owned',?)",-1,&q,NULL)==SQLITE_OK);
 struct json_object *run_status=get(input,"runStatus");sqlite3_bind_text(q,1,run_status?json_object_get_string(run_status):"failed",-1,SQLITE_TRANSIENT);
 check(sqlite3_step(q)==SQLITE_DONE);sqlite3_finalize(q);
 int model_markers=-1;
#ifdef __APPLE__
 if(json_object_get_boolean(get(input,"modelProbe"))){
  check(dc_turn_feedback_recover_interruptions(&store));
  dc_turn_feedback_begin_model_request(&store,"owned","run",get(input,"state"),10);
  check(sqlite3_prepare_v2(store.db,"SELECT count(*) FROM desktop_model_requests",-1,&q,NULL)==SQLITE_OK);
  check(sqlite3_step(q)==SQLITE_ROW);model_markers=sqlite3_column_int(q,0);sqlite3_finalize(q);
  check(dc_turn_feedback_recover_interruptions(&store));
 }
#endif
 struct json_object *request=json_object_new_object();json_object_object_add(request,"chat",json_object_new_string("owned"));
 struct json_object *cursor=get(input,"through");if(cursor)json_object_object_add(request,"through",json_object_get(cursor));
 int changes=sqlite3_total_changes(store.db);
 struct json_object *reply=dc_turn_feedback_request(&store,request);check(reply!=NULL);
 check(sqlite3_total_changes(store.db)==changes);
 if(model_markers>=0)json_object_object_add(reply,"modelMarkers",json_object_new_int(model_markers));
 puts(json_object_to_json_string_ext(reply,JSON_C_TO_STRING_PLAIN));
 json_object_put(reply);json_object_put(request);json_object_put(input);sqlite3_close(store.db);return 0;
}
'''


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--native-library", type=Path,
                        help="Run admission-card regressions only against a supplied current macOS dylib, with real host eligibility helpers")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    source = out / "host.c"
    source.write_text(HOST)
    binary = out / "host"
    sources = ["desktop/turn_feedback.c", "modules/agent_presentation/presentation.c",
               "dunlin-compact/runtime/json.c", "dunlin-compact/plugins/text.c",
               "modules/content/hash.c"]
    deps = ROOT / "build/native-deps/macos26" if args.native_library else Path("/opt/homebrew/opt/json-c")
    flags = ["-std=c11", "-D_DARWIN_C_SOURCE", "-Wall", "-Wextra", "-Werror",
             "-I" + str(ROOT), "-I" + str(ROOT / "include"), "-I" + str(deps / "include")]
    if args.sanitize:
        flags += ["-g", "-O1", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    if args.native_library:
        assert not args.sanitize, "The supplied SDK itself is not sanitizer-instrumented"
        command = ["cc", *flags, "-DDC_CARD_NATIVE_LIBRARY", str(source),
                   str(args.native_library.resolve()), "-lsqlite3", "-o", str(binary)]
    else:
        command = ["cc", *flags, str(source), *[str(ROOT / s) for s in sources],
                   str(deps / "lib/libjson-c.a"), "-lsqlite3", "-o", str(binary)]
    inputs = [ROOT / s for s in sources] + [Path(__file__).resolve()]
    inputs += sorted((ROOT / "include").rglob("*.h"))
    inputs += [ROOT / "desktop" / s for s in ("internal.h", "turn_feedback.h", "session_outcomes.h")]
    inputs += sorted((deps / "include/json-c").glob("*.h")) + [deps / "lib/libjson-c.a"]
    if args.native_library:
        inputs.append(args.native_library.resolve())
    manifest = dict(environment=platform.platform(), command=command,
                    compiler=subprocess.check_output(["cc", "--version"], text=True),
                    inputs=[dict(path=str(p), sha256=digest(p)) for p in inputs])
    # Snapshot exact inputs before compiling; later concurrent changes cannot be
    # accidentally claimed as these inputs. Verify identity again after tests.
    for i, path in enumerate(inputs):
        (out / ("input-%03d" % i)).write_bytes(path.read_bytes())
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    compiled = subprocess.run(command, capture_output=True, text=True)
    (out / "compile.log").write_text(compiled.stdout + compiled.stderr)
    assert compiled.returncode == 0, compiled.stderr
    manifest["binary"] = dict(path=str(binary), sha256=digest(binary))
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    observations = []

    def card(receipt, *, error="execution_failed", status=1, extra=(), tools_extra=(),
             facts=None, detail="same tool and arguments failed three times", active=False,
             run_status="failed", arguments=None, amend=None, expect_empty=False):
        raw = json.dumps(receipt, ensure_ascii=False) if isinstance(receipt, dict) else receipt
        messages = [dict(role="user", content="Write the requested file."),
                    dict(role="assistant", content="FAILURE_BEFORE_IS_NOT_NEXT",
                         reasoning_content="PRIVATE_REASONING_MUST_NOT_APPEAR",
                         tool_calls=[dict(id="write-1", type="function", function=dict(
                             name="write_file", arguments=json.dumps(dict(path="out/卡片.html"))))]),
                    dict(role="tool", tool_call_id="write-1", content=raw), *extra]
        state = dict(messages=messages, active=active, status=status, detail=detail,
                     _dunlin_run="run")
        if active:
            state["pending"] = dict(id="pending")
        tools = [dict(run="run", proposal=1, call_id="write-1", name="write_file",
                      arguments=json.dumps(arguments if arguments is not None else dict(path="out/卡片.html")),
                      result=raw, result_sequence=2, stage="committed", outcome=error), *tools_extra]
        payload = dict(state=state, tools=tools, facts=facts or {}, runStatus=run_status)
        if amend:
            amend(payload)
        sent = json.dumps(payload, ensure_ascii=False)
        run = subprocess.run([str(binary)], input=sent + "\n", capture_output=True, text=True)
        item = dict(input=payload, exit_code=run.returncode, stderr=run.stderr)
        if run.returncode == 0:
            item["output"] = json.loads(run.stdout)
        observations.append(item)
        (out / "observations.json").write_text(json.dumps(observations, ensure_ascii=False, indent=2) + "\n")
        assert run.returncode == 0, item
        if "expectModelMarkers" in payload:
            assert item["output"]["modelMarkers"] == payload["expectModelMarkers"], item
        rows = item["output"]["data"]
        if status == 0 or expect_empty:
            assert rows == [], rows
            return None
        assert len(rows) == 1, rows
        assert "PRIVATE_REASONING" not in rows[0]["text"]
        assert "FAILURE_BEFORE" not in rows[0]["text"]
        return rows[0]

    validation = ('Invalid arguments. {"error":"invalid_offset","nextOffset":0,'
                  '"message":"offset must be a nonnegative integer no greater than INT64_MAX. '
                  'Retry read_file with offset=0, then continue from nextOffset."}. '
                  'This tool did not run. Continue from the settled results; '
                  'correct the arguments or choose another suitable tool.')
    admission_detail = ("Tool read_file failed with identical arguments 3 consecutive times; "
                        "review the cause before proposing another call. Last failure: " + validation)

    def admission_fixture(payload, change=None):
        listing = '[{"path":"AI_MEMORY.md","directory":false}]'
        messages = [dict(role="user", content="Read the owned file."),
                    dict(role="assistant", content=None, tool_calls=[dict(id="list-1", type="function",
                         function=dict(name="list_files", arguments='{"path":""}'))]),
                    dict(role="tool", tool_call_id="list-1", content=listing)]
        tools = [dict(run="run", proposal=1, call_id="list-1", name="list_files", arguments='{"path":""}',
                      result=listing, result_sequence=2, stage="committed", outcome="completed")]
        for index in range(3):
            call = "invalid-%d" % index
            arguments = json.dumps(dict(path="AI_MEMORY.md", offset=-1, max_bytes=1048576), sort_keys=bool(index))
            proposal = len(messages)
            messages += [dict(role="assistant", content=None, tool_calls=[dict(id=call, type="function",
                         function=dict(name="read_file", arguments=arguments))]),
                         dict(role="tool", tool_call_id=call, content=validation)]
            tools.append(dict(run="run", proposal=proposal, call_id=call, name="read_file", arguments=arguments,
                              result=validation, result_sequence=proposal+1, stage="not_executed", outcome=None))
        payload["state"].update(messages=messages, repair=dict(kind="observation", phase="used", name="read_file", id="invalid-0"),
                                _dunlin_job_turn=False)
        payload["tools"] = tools
        if change:
            change(payload)

    def admission(change=None, **kwargs):
        return card(validation, detail=kwargs.pop("detail", admission_detail),
                    amend=lambda p: admission_fixture(p, change), **kwargs)

    helped = admission()
    assert "同一工具和相同参数已连续失败3次，需要协助" in helped["text"], helped
    assert "read_file" in helped["text"] and "AI_MEMORY.md" in helped["text"], helped
    assert "offset=-1" in helped["text"] and "INT64_MAX" in helped["text"], helped
    assert "offset 改为 0" in helped["text"] and "nextOffset" in helped["text"], helped
    assert "前序操作未完成" not in helped["text"] and "模型未提供失败后的下一步" in helped["text"], helped
    assert "已保存 1 次工具结果，其中 0 次失败；另有 3 次未执行" in helped["text"], helped
    assert helped["status"] == 1 and helped["detail"] == admission_detail
    assert "需要协助" not in admission(detail="tool failed 3 times")["text"]
    assert "需要协助" not in admission(detail=admission_detail.replace("Tool read_file", "Tool write_file"))["text"]
    for key, value in [("stage", "pending"), ("result_sequence", None), ("result_sequence", 7),
                       ("proposal", 5), ("arguments", '{"path":"unrelated"}'), ("outcome", "unknown")]:
        row = admission(lambda p, k=key, v=value: p["tools"][-1].update({k: v}))
        assert "同一工具和相同参数已连续失败3次" not in row["text"], row
    def mismatched_admission(payload):
        payload["state"]["messages"][-1]["tool_call_id"] = "unrelated-call"
    assert "同一工具和相同参数已连续失败3次" not in admission(mismatched_admission)["text"]
    assert "同一工具和相同参数已连续失败3次" not in admission(
        lambda p: p["state"]["messages"][-1].update(content="unmatched receipt"))["text"]
    def skipped_admission(payload):
        payload["tools"][-1]["result"] = "not executed: preceding command failed; awaiting correction"
        payload["state"]["messages"][-1].update(content=payload["tools"][-1]["result"], _dunlin_observation="skipped")
    assert "同一工具和相同参数已连续失败3次" not in admission(skipped_admission)["text"]
    def skipped_sibling(payload):
        arguments = '{"path":"other.txt"}'
        payload["state"]["messages"][-2]["tool_calls"].append(dict(id="skip-1", type="function",
             function=dict(name="read_file", arguments=arguments)))
        skipped = "not executed: preceding command failed; awaiting correction"
        payload["state"]["messages"].append(dict(role="tool", tool_call_id="skip-1", content=skipped, _dunlin_observation="skipped"))
        payload["tools"].append(dict(run="run", proposal=7, call_id="skip-1", name="read_file", arguments=arguments,
                                     result=skipped, result_sequence=9, stage="not_executed", outcome=None))
    with_sibling = admission(skipped_sibling)
    assert "同一工具和相同参数已连续失败3次，需要协助" in with_sibling["text"]
    assert "另有 4 次未执行" in with_sibling["text"] and "offset 改为 0" in with_sibling["text"]
    def differing_arguments(payload):
        for index, record in enumerate(payload["tools"][1:]):
            arguments=json.dumps(dict(path="AI_MEMORY.md", offset=-1-index, max_bytes=1048576))
            record["arguments"]=arguments
            payload["state"]["messages"][record["proposal"]]["tool_calls"][0]["function"]["arguments"]=arguments
    def forged_later_failure(payload):
        differing_arguments(payload)
        arguments='{"path":"out/fixture","text":"owned","expected_sha256":"new"}'
        payload["state"]["messages"] += [dict(role="assistant", content=None, tool_calls=[dict(id="later-effect", type="function",
             function=dict(name="write_file", arguments=arguments))]),
             dict(role="tool", tool_call_id="later-effect", content=admission_detail)]
        payload["tools"].append(dict(run="run", proposal=9, call_id="later-effect", name="write_file", arguments=arguments,
                                     result=admission_detail, result_sequence=10, stage="committed", outcome="failed"))
    forged=admission(forged_later_failure)
    assert "参数校验未通过的工具：read_file" not in forged["text"] and "offset 改为 0" not in forged["text"]
    assert "同一工具和相同参数已连续失败3次" not in forged["text"]
    assert "已保存 2 次工具结果，其中 1 次失败；另有 3 次未执行" in forged["text"]
    assert "同一工具和相同参数已连续失败3次" not in admission(differing_arguments)["text"]
    unknown_admission = admission(status=5, active=True, run_status="unknown")
    assert unknown_admission["requiresRecovery"] and not unknown_admission["canContinue"]
    assert "offset 改为 0" not in unknown_admission["text"]
    open_pending = admission(active=True, run_status="unknown")
    assert "offset 改为 0" not in open_pending["text"] and not open_pending["canContinue"]
    if not args.native_library:
        blocked_admission = admission(facts=dict(blocked=True, retryable=True))
        assert blocked_admission["retryBlocked"] == "tool_receipts" and not blocked_admission["canContinue"]
        assert "offset 改为 0" not in blocked_admission["text"] and "retryRun" not in blocked_admission

    if args.native_library:
        for p, recorded in zip(inputs, manifest["inputs"]):
            assert digest(p) == recorded["sha256"], "input changed during check: " + str(p)
        manifest.update(cases=len(observations), result="pass", scope="Current native SDK admission-card integration only")
        (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        print("PASS %d current-native SDK admission-card regression cases; zero projection writes" % len(observations))
        return

    parent = dict(error="parent_missing", path="out/卡片.html", effectApplied=False,
                  fix="先创建项目内的 out 目录，再仅重试这个文件。")
    row = card(parent)
    assert "write_file" in row["text"] and "父目录不存在" in row["text"], row
    assert "out/卡片.html" in row["text"] and parent["fix"] in row["text"], row
    assert "模型未提供失败后的下一步" in row["text"] and "宿主建议" in row["text"], row
    assert row["status"] == 1 and row["detail"] == "same tool and arguments failed three times"
    assert row["canContinue"] and "retryRun" not in row
    alias = card(dict(error="workspace_parent_missing", path="receipt/卡片.html"), arguments={})
    assert "父目录不存在" in alias["text"] and "receipt/卡片.html" in alias["text"], alias
    assert "mkdir_workspace" in alias["text"], alias
    def command_receipt(payload):
        payload["tools"][0].update(name="shell", arguments='{"command":"node --version"}')
        payload["state"]["messages"][1]["tool_calls"][0]["function"].update(
            name="shell", arguments='{"command":"node --version"}')

    enable = "本机命令执行器不可用，当前程序探测未执行。可通过 设置 → 命令执行环境 启用本机执行器"
    unavailable = dict(error="executor_unavailable", effectApplied=False, message=enable,
                       hostObservations=[dict(status="found", exit_code=0)], unexecutedSegment=1)
    projection = card(unavailable, amend=command_receipt)
    assert enable in projection["text"] and "启用操作不会自动重跑命令" in projection["text"], projection
    assert "探测未完成" in projection["text"] and "本次探测未执行" not in projection["text"], projection
    assert "executor_unavailable" not in projection["text"], projection
    fallback = card(dict(error="executor_unavailable", effectApplied=False), amend=command_receipt)
    assert "探测未完成" in fallback["text"] and "探测未执行" not in fallback["text"] and "设置 → 命令执行环境" in fallback["text"], fallback
    for applied in (True, 0, "false", None, [], {}):
        untrusted = card(dict(error="executor_unavailable", effectApplied=applied, message=enable,
                             fix="探测未执行"), amend=command_receipt)
        assert "探测未执行" not in untrusted["text"] and "启用本机执行器" not in untrusted["text"], untrusted
    uncertain_probe = card(unavailable, error="unknown", run_status="unknown", active=True,
                           amend=command_receipt)
    assert uncertain_probe["requiresRecovery"] and "探测未执行" not in uncertain_probe["text"], uncertain_probe
    assert "探测未完成" not in uncertain_probe["text"], uncertain_probe
    assert "启用本机执行器" not in uncertain_probe["text"], uncertain_probe

    for code, chinese in [("permission_denied", "权限"),
                          ("parent_unsafe", "父目录越出工作区、包含符号链接或不是目录"),
                          ("workspace_registry_unavailable", "工作区登记"),
                          ("file_version_conflict", "文件版本")]:
        row = card(dict(error=code, path="out/卡片.html", effectApplied=False))
        assert chinese in row["text"] and "write_file" in row["text"] and "宿主建议" in row["text"], row
        if code == "file_version_conflict":
            assert row["continuationKind"] == code
    for message in ["missing file contents", "file exceeds write limit",
                    "patch source fragment not found", "patch source fragment occurs more than once"]:
        row = card(dict(error="invalid_arguments", message=message, effectApplied=False))
        assert "参数不满足要求" in row["text"] and message in row["text"], row
        assert "重新准备参数" in row["text"] and "invalid_arguments" not in row["text"], row
    legacy = card("unsafe or inaccessible parent directory")
    assert "未提供具体失败原因" in legacy["text"] and "unsafe" not in legacy["text"], legacy
    assert "unsafe" not in card(dict(error="unsafe"))["text"]
    unknown_code = card(dict(error="new_failure_code"))
    assert "new_failure_code" in unknown_code["text"], unknown_code
    next_text = "下一步我会先读取文件的当前版本，再准备修改。"
    note = card(parent, extra=[dict(role="assistant", content=next_text)])
    assert next_text in note["text"] and "模型在失败后的公开说明（原文）" in note["text"], note
    assert "模型未提供" not in note["text"], note
    long_note = card(parent, extra=[dict(role="assistant", content="中文" * 2000)])
    assert len(long_note["text"].encode()) < 4096
    sibling = dict(run="run", proposal=3, call_id="read-2", name="read_file",
                   arguments='{"path":"other.txt"}', result='{"text":"ok"}',
                   result_sequence=4, stage="committed", outcome="completed")
    after = [dict(role="assistant", content="READ_ALREADY_EXECUTED_NOT_NEXT", tool_calls=[{}]),
             dict(role="tool", tool_call_id="read-2", content=sibling["result"])]
    later_success = card(parent, extra=after, tools_extra=[sibling])
    assert "write_file" in later_success["text"] and "父目录不存在" in later_success["text"]
    assert "READ_ALREADY_EXECUTED" not in later_success["text"]
    assert "模型未提供失败后的下一步" in later_success["text"]
    repeats, repeated_tools = [], []
    for i in (2, 3):
        call = "write-%d" % i
        repeats += [dict(role="assistant", content=None, tool_calls=[dict(id=call)]),
                    dict(role="tool", tool_call_id=call, content=json.dumps(parent))]
        repeated_tools.append(dict(run="run", proposal=2*i-1, call_id=call, name="write_file",
                                   arguments='{"path":"out/卡片.html"}', result=json.dumps(parent),
                                   result_sequence=2*i, stage="committed", outcome="execution_failed"))
    repeated_detail = ("Tool write_file failed with identical arguments 3 consecutive times; "
                       "review the cause before proposing another call. Last failure: " + json.dumps(parent))
    three = card(parent, extra=repeats, tools_extra=repeated_tools, detail=repeated_detail)
    assert "已保存 3 次工具结果，其中 3 次失败" in three["text"] and "write_file" in three["text"]
    assert "模型未提供失败后的下一步" in three["text"]
    assert "同一工具和相同参数已连续失败3次，需要协助" in three["text"]
    assert three["detail"] == repeated_detail and three["status"] == 1
    totals_only = card(parent, extra=repeats, tools_extra=repeated_tools)
    assert "需要协助" not in totals_only["text"]
    for wrong_detail in ["Tool write_file failed 3 times", "prefix " + repeated_detail,
                         repeated_detail.replace("3 consecutive", "2 consecutive")]:
        assert "需要协助" not in card(parent, detail=wrong_detail)["text"]
    quoted = card(dict(error="diagnostic", message=repeated_detail))
    assert "同一工具和相同参数已连续失败3次" not in quoted["text"]
    for other_status in (2, 3, 4, 5, 7):
        assert "需要协助" not in card(parent, status=other_status, detail=repeated_detail)["text"]
    # A later effect with no settled receipt must not turn a repair suggestion
    # into advice to repeat an operation whose result is unknown.
    pending = dict(sibling, stage="pending", outcome="unknown", result=None, result_sequence=None)
    uncertain = card(parent, extra=after[:1], tools_extra=[pending], status=5, active=True,
                     run_status="unknown")
    assert not uncertain["canContinue"] and uncertain["requiresRecovery"], uncertain
    assert "retryRun" not in uncertain and "resumeRun" not in uncertain
    assert "不要重新发送相同执行" in uncertain["text"] and parent["fix"] not in uncertain["text"]
    blocked = card(parent, facts=dict(blocked=True, retryable=True))
    assert blocked["retryBlocked"] == "tool_receipts" and not blocked["canContinue"]
    assert "retryRun" not in blocked and "resumeRun" not in blocked
    assert "父目录不存在" in blocked["text"] and parent["fix"] not in blocked["text"]
    def missing_pair(payload):
        payload["state"]["messages"][2] = dict(role="assistant", content="UNPAIRED_NOT_A_PLAN")
    unpaired = card(parent, amend=missing_pair)
    assert "部分收据尚不能完整关联" in unpaired["text"] and parent["fix"] not in unpaired["text"]
    assert "UNPAIRED_NOT_A_PLAN" not in unpaired["text"]
    def wrong_id(payload):
        payload["state"]["messages"][2]["tool_call_id"] = "some-other-call"
    mismatched = card(parent, extra=[dict(role="assistant", content="MISMATCHED_NOT_A_PLAN")], amend=wrong_id)
    assert "MISMATCHED_NOT_A_PLAN" not in mismatched["text"] and parent["fix"] not in mismatched["text"]
    def prior_turn(payload):
        state = payload["state"]
        state["_dunlin_turn_outcomes"] = [dict(message=0, through=2, status=1, detail="prior failure", run="run")]
        state["messages"] += [dict(role="user", content="new question"),
                              dict(role="assistant", content="NEW_TURN_NOT_A_PLAN")]
        state["status"] = 0
    older = card(parent, amend=prior_turn)
    assert "NEW_TURN" not in older["text"] and older["through"] == 2 and not older["canContinue"]
    card(parent, amend=lambda p: p.update(through=1), expect_empty=True)
    # Unknown-only receipt must never acquire a confirmed failure label.
    only_unknown = card(parent, error="unknown", status=5, active=True, run_status="unknown",
                        amend=lambda p: p["tools"][0].update(stage="pending", result_sequence=None))
    assert "已记录的失败工具" not in only_unknown["text"] and not only_unknown["canContinue"]
    for code in (2, 3, 4, 7):
        ended = card(parent, status=code)
        assert ended["status"] == code and ended["detail"] == "same tool and arguments failed three times"
    no_replay = card(parent, extra=after[:1], tools_extra=[pending], facts=dict(retryable=True))
    assert not no_replay["canContinue"] and "retryRun" not in no_replay and "resumeRun" not in no_replay
    completed = card(dict(status="written"), status=0, error="completed", detail="done")
    # A successful turn produces no terminal failure row; checked separately
    # below by the host response rather than manufacturing a success card.
    assert completed is None

    def cold_request(kind, phase, **other):
        def amend(payload):
            payload.update(modelProbe=True, expectModelMarkers=int(kind == "observation" and phase == "used" and not other))
            state = payload["state"]
            state.pop("pending", None)
            state.update(active=True, rounds=2, repair=dict(kind=kind, phase=phase, id="write-1", name="write_file"), **other)
        return amend

    cold = card(parent, active=True, run_status="running", amend=cold_request("observation", "used"))
    assert cold["resumeRun"] == "run" and "应用关闭时模型请求尚未保存结果" in cold["text"], cold
    assert not cold["canContinue"] and "retryRun" not in cold
    for kind, phase in [("execution", "ready"), ("execution", "sent"), ("execution", "used"),
                        ("observation", "ready"), ("observation", "sent"),
                        ("observation_limit", "used"), ("observation", "unknown"), ("unknown", "used")]:
        card(parent, active=True, run_status="running", amend=cold_request(kind, phase), expect_empty=True)
    for key in ("required_retry", "proposal_retry", "model_retry", "parallel_reads", "sealed"):
        card(parent, active=True, run_status="running", amend=cold_request("observation", "used", **{key: {"phase": "sent"}}), expect_empty=True)
    pending_cold = card(parent, active=True, run_status="running", amend=cold_request("observation", "used", pending={"id": "pending"}))
    assert pending_cold["requiresRecovery"] and "resumeRun" not in pending_cold and not pending_cold["canContinue"]
    unsettled = card(parent, active=True, run_status="running", facts=dict(settled=False), amend=cold_request("observation", "used"))
    assert unsettled["retryBlocked"] == "tool_receipts" and "resumeRun" not in unsettled and not unsettled["canContinue"]

    for p, recorded in zip(inputs, manifest["inputs"]):
        assert digest(p) == recorded["sha256"], "input changed during check: " + str(p)
    manifest["cases"] = len(observations)
    manifest["result"] = "pass"
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print("PASS %d independent production C terminal-card projection cases; zero projection writes" % len(observations))


if __name__ == "__main__":
    main()
