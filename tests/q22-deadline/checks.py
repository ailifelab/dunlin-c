"""离线矩阵的判据。把 HTTP 到达、实际完成的工具以及前台结果分别验收。"""
import csv
import json

from drive import fixture, sha
from desktop_provider_context_recovery import ERROR_DETAIL, check_source_receipt, read_tool


def matrix():
    cases = {}

    def add(name, task, request, expected, stage=-1, mode="normal"):
        cases[name] = dict(task=task, request=request, expected=expected, stage=stage, mode=mode)

    for policy, task in (("unset", None), ("zero", 0), ("limited", 1500)):
        # 同一列的单次请求预算相同，只有 task_timeout_ms 和注入时点不同。
        for label, stage, limited in (("base", -1, "summary-limit"), ("proposal", 3, "before-read"),
                                      ("returned", 44, "after-read")):
            add(f"{policy}-{label}", task, 5000, limited if task else "recover", stage)
        add(f"{policy}-cancel", task, 5000, "cancel", mode="cancel")
        add(f"{policy}-cancel-delay", task, 5000, "cancel", 0 if task else 3, "cancel")
        add(f"{policy}-cancel-sync", task, 5000, "cancel-sync", 3, "cancel-sync")
        add(f"{policy}-main", task, 5000 if task else 600, "main-limit" if task else "request-limit",
            mode="main")
        add(f"{policy}-short", task, 600, "recover")
        add(f"{policy}-short-delay", task, 600, "before-read" if task else "recover", 3)
    add("limited-admission", 1500, 5000, "summary-limit", 0)
    add("limited-start", 1500, 5000, "before-model", 40)
    add("original-request", 8000, 600, "recover")
    return cases


def expected_flow(expected):
    reads = ["read"] * 4
    if expected == "before-model":
        return [], 0
    if expected in ("before-read", "cancel-sync"):
        return ["read"] * 3, 2
    if expected == "after-read":
        return reads, 4
    if expected in ("main-limit", "request-limit"):
        return reads + ["main-stall"], 4
    tail = ["summary"] * 3 + ["final"] if expected == "recover" else []
    return reads + ["overflow", "summary-timeout"] + tail, 4


def timings(path):
    with path.open() as stream:
        rows = list(csv.DictReader(stream))
    syncs = [row for row in rows if row["operation"] == "sync" and int(row["stage"]) < 99]
    marks = [int(row["stage"]) for row in rows if row["operation"] == "mark"]
    delayed = [row for row in rows if int(row["delay_ms"])]
    return dict(injected=delayed, syncCount=len(syncs), marks=marks,
                syncUs=sum(int(row["wall_us"]) for row in syncs))


def check_clock(log, timer):
    spec = log["spec"]
    stage = spec["stage"]
    events = log["events"]
    start, = [e["us"] for e in events if e["kind"] == "turn.start"]
    finish, = [e["us"] for e in events if e["kind"] == "turn.end"]
    assert 0 <= start < finish <= log["elapsedUs"]
    marks = list(range(len(log["requests"]) + 1))
    if stage == 40:
        marks.insert(1, 40)
    if stage == 44:
        marks.insert(5, 44)
    assert timer["marks"] == marks + [99] and timer["syncCount"] > 0, timer
    if stage < 0:
        assert not timer["injected"]
    else:
        sync, = timer["injected"]
        assert (int(sync["stage"]), sync["operation"], sync["kind"], sync["rc"]) == (stage, "sync", "1", "0")
        begin, duration = int(sync["start_us"]), int(sync["wall_us"])
        assert int(sync["delay_ms"]) == 2000 and duration >= 2000000
        assert begin + duration <= finish
        if stage == 0:
            assert begin + duration < start
        elif stage == 40:
            assert start <= begin
        elif stage == 3:
            assert begin > start
            assert log["arrivalsMs"][2] <= begin / 1000 + 1
            if len(log["requests"]) > 3:
                assert log["arrivalsMs"][3] + 1 >= (begin + duration) / 1000
            if spec["mode"] == "cancel-sync":
                sent, = log["cancelSignal"]
                assert begin < sent < begin + duration and sent <= log["cancelledAt"][0]
        else:
            post, = [e["us"] for e in events if e["kind"] == "tool.post_execute" and e["value"] == "owned-read-4"]
            assert start < post <= begin
    if spec["expected"] in ("summary-limit", "main-limit", "before-read", "after-read", "before-model"):
        assert finish - start >= 1500000 * .8
    if spec["expected"] in ("request-limit", "recover"):
        index = 4 if spec["expected"] == "request-limit" else 5
        assert finish / 1000 - log["arrivalsMs"][index] >= .8 * spec["request"]


def check_flow(log):
    spec, cfg = log["spec"], log["config"]
    assert not log["errors"], log["errors"]
    assert ("task_timeout_ms" in cfg) == (spec["task"] is not None)
    assert cfg.get("task_timeout_ms") == spec["task"] and cfg["timeout_ms"] == spec["request"]
    assert cfg["desktop_tools"] == "readOnly" and not log["approvals"]
    requests = log["requests"]
    phases = [r["phase"] for r in requests]
    expected, reads = expected_flow(spec["expected"])
    assert phases == expected, (phases, expected)
    assert len(requests) == len(log["arrivalsMs"])
    fixture.check_transport(requests)
    if "summary-timeout" in phases:
        assert requests[5]["bytes"] > fixture.SMALLER_LIMIT
    if "final" in phases:
        assert all(r["bytes"] <= fixture.SMALLER_LIMIT for r in requests[6:-1])
        assert set(log["covered"]) == {f"owned-read-{i}" for i in range(1, 4)}
    else:
        assert not log["covered"]
    ids = [f"owned-read-{i+1}" for i in range(reads)]
    for event in ("tool.start", "tool.post_execute", "tool.finalized", "tool.result"):
        assert [e["value"] for e in log["events"] if e["kind"] == event] == ids, event
    assert bool(log["cancelledAt"]) == (spec["mode"] in ("cancel", "cancel-sync"))
    if spec["mode"] == "cancel":
        assert log["cancelledAt"][0] / 1000 + 1 >= log["arrivalsMs"][5]


def check_disk(log, raw):
    saved, rows, events, messages = raw
    data, cold, again = log["snapshots"]
    assert data == cold == again and data["httpCount"] == len(log["requests"])
    assert data["grants"] == 0 and log["filesUnchanged"]
    assert data["atimes"] == log["atimesAfterClose"]
    assert not saved.get("active") and not saved.get("pending")
    (run, status), = data["runs"]
    assert status == log["result"]["status"] == data["segmentStatus"]
    assert run == saved["_dunlin_run"]
    fixture.assert_paired(saved["messages"])
    pairs = fixture.tool_results(saved["messages"])
    phases, reads = expected_flow(log["spec"]["expected"])
    assert len(rows) == len(pairs) == phases.count("read")
    for i, (path, content) in enumerate(fixture.FILES.items(), 1):
        assert (data["atimes"][path] > 1000000000) == (i <= reads), path
        if i > len(rows):
            continue
        owner, call, name, args, stage, outcome, value, sequence = rows[i-1]
        tool, field = read_tool("recover", i)
        assert owner == run and call == f"owned-read-{i}" and name == tool
        assert json.loads(args) == {field: path} and pairs[i-1] == (call, value)
        assert saved["messages"][sequence]["tool_call_id"] == call
        if i <= reads:
            assert (stage, outcome) == ("committed", "completed")
            check_source_receipt("recover", i, path, content, value)
        else:
            assert (stage, outcome) == ("not_executed", None) and value
    received = max(0, min(4, len(phases) - 1))
    assert log["wireReceipts"] == [(k, sha(v.encode())) for k, v in pairs[:received]]
    for message in messages:
        assert message["content"] == saved["messages"][message["sequence"]]["content"]
        assert sha(message["content"].encode()) == message["sourceHash"]
    assert [m["content"] for m in messages if m["role"] == "tool"] == [v for _, v in pairs]
    persisted = json.dumps([saved, rows, events, messages, log["result"], data["outcomes"]])
    assert all(marker not in persisted for marker in (fixture.PARTIAL, ERROR_DETAIL, fixture.SECRET.decode()))


def check_trace(log, raw, sdk, state):
    events = raw[2]
    wire = log["requests"]
    # 未溢出时所有调用都有 usage，原夹具的 partial=True 只适用于存在缺失用量的轮次。
    if not wire:
        assert log["snapshots"][0]["usage"] is None
    elif any(row["usage"] is None for row in wire):
        fixture.verify_trace(sdk, state, wire, log["result"]["status"], no_retry=True)
        fixture.receipt_state(state, fixture.tool_results(raw[0]["messages"]), "recover")
    else:
        assert not log["snapshots"][0]["usage"]["partial"]
        for field, key in (("inputTokens", "prompt_tokens"), ("outputTokens", "completion_tokens"),
                           ("totalTokens", "total_tokens")):
            assert log["snapshots"][0]["usage"][field] == sum(r["usage"][key] for r in wire)
    assert not any(e["kind"].startswith("model.retry.") for e in events)
    for names in (("model.request", "context.model.request"), ("model.metrics", "context.model.metrics"),
                  ("model.request.end", "context.model.end")):
        parts = [e for e in events if e["kind"] in names]
        assert [e["attempt"] for e in parts] == list(range(1, len(wire) + 1))
        for event, request in zip(parts, wire):
            assert event["kind"] == names[int(not request["stream"])]
            if event["kind"].endswith(".end"):
                body = event["body"]
                assert body["accepted"] == (request["usage"] is not None)
                if request["phase"] == "summary-timeout" and log["spec"]["expected"] == "recover":
                    assert body["status"] == 5 and body["error"] == "model request timed out"
                if request["phase"] == "summary-timeout" and log["spec"]["expected"] == "cancel":
                    assert body["status"] == 6
    assert sum(e["kind"] == "context.compacted" for e in events) == int(log["spec"]["expected"] == "recover")


def check_front(log, raw):
    expected = log["spec"]["expected"]
    data = log["snapshots"][0]
    result = log["result"]
    for source in (raw[0]["messages"], raw[3]):
        assert [m["content"] for m in source if m["role"] == "user"] == [fixture.PROMPT]
        answers = [m["content"] for m in source if m["role"] == "assistant" and m.get("content")]
        assert answers == ([fixture.ANSWER] if expected == "recover" else [])
    delta = "".join(e["value"] for e in log["events"] if e["kind"] == "delta")
    assert fixture.PARTIAL not in json.dumps(log["events"])
    if expected == "recover":
        assert result["status"] == "completed" and result["text"] == delta == fixture.ANSWER
        assert not data["outcomes"]
        return
    assert not delta
    outcome, = data["outcomes"]
    assert result["text"] == outcome["detail"] == data["detail"]
    assert outcome["through"] == data["messages"][-1]["sequence"]
    assert outcome["canContinue"] and outcome["retryRun"] == data["runs"][0][0]
    assert not outcome.get("requiresRecovery")
    reads = expected_flow(expected)[1]
    if reads:
        assert f"已保存 {reads} 次工具结果" in outcome["text"]
    else:
        assert "执行成功" not in outcome["text"]
    if expected in ("before-read", "cancel-sync"):
        assert "1 次未执行" in outcome["text"]
    if expected in ("cancel", "cancel-sync"):
        assert result["status"] == "cancelled" and outcome["status"] == 2
        assert "timeoutReason" not in outcome and "停止" in outcome["text"]
    else:
        assert result["status"] == "timeout" and outcome["status"] == 7
        if expected == "request-limit":
            assert outcome["timeoutReason"] == "model_request_timeout" and "模型请求超时" in outcome["text"]
        else:
            assert outcome["timeoutReason"] == "turn_timeout" and "整轮" in outcome["text"]
