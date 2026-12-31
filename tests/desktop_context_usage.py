"""context.usage 只读视图：窗口能力计算与最近主回合用量统计。无模型、无子进程。"""
import ctypes as C, json, os, sqlite3, sys, tempfile
from pathlib import Path
lib = C.CDLL(str(Path(sys.argv[1]).resolve()))
P, S = C.c_void_p, C.c_char_p
for name, args, result in (("dc_open", [S], P), ("dc_close", [P], None), ("dc_free", [P], None),
                           ("dc_workspace_request", [P, S], P), ("dc_read_view", [S, S], P),
                           ("dc_add_chat", [P, S, S, S], C.c_int)):
    f = getattr(lib, name); f.argtypes, f.restype = args, result
def parse(raw):
    assert raw
    try: return json.loads(C.string_at(raw))
    finally: lib.dc_free(raw)
def call(store, op, **kw):
    reply = parse(lib.dc_workspace_request(store, json.dumps(dict(op=op, **kw), ensure_ascii=False).encode()))
    assert reply["ok"], reply
    return reply.get("data")
def read(root, op, **kw):
    return parse(lib.dc_read_view(os.fsencode(root), json.dumps(dict(op=op, **kw), ensure_ascii=False).encode()))
def write_trajectory(root, chat, input_tokens, output_tokens, kind="model.metrics"):
    path = Path(root) / "trajectory.sqlite"
    db = sqlite3.connect(path)
    db.executescript("DROP TABLE IF EXISTS events; DROP TABLE IF EXISTS segments;"
                     "CREATE TABLE segments(id TEXT PRIMARY KEY,chat TEXT NOT NULL,run TEXT NOT NULL,"
                     "model TEXT NOT NULL,protocol TEXT NOT NULL,started INTEGER NOT NULL,duration INTEGER,"
                     "first_text INTEGER,source_start INTEGER NOT NULL,source_end INTEGER,status TEXT NOT NULL,"
                     "partial INTEGER NOT NULL DEFAULT 0,model_attempts INTEGER);"
                     "CREATE TABLE events(id INTEGER PRIMARY KEY,segment TEXT NOT NULL,kind TEXT NOT NULL,"
                     "ms INTEGER NOT NULL,attempt INTEGER NOT NULL,body TEXT NOT NULL,partial INTEGER NOT NULL DEFAULT 0);")
    db.execute("INSERT INTO segments VALUES('seg-1',?,'run','owned-model','chat',1,10,NULL,0,10,'completed',0,1)", (chat,))
    db.execute("INSERT INTO events(segment,kind,ms,attempt,body) VALUES(?,?,1,1,?)",
               ("seg-1", kind, json.dumps(dict(input_tokens=input_tokens, output_tokens=output_tokens))))
    db.commit(); db.close()
with tempfile.TemporaryDirectory(prefix="context-usage-") as temp:
    root = Path(temp) / "data"; root.mkdir(mode=0o700)
    store = lib.dc_open(os.fsencode(root)); assert store
    call(store, "config.save", revision=0, providers=[dict(id="p", routeID="r", name="P",
         endpoint="http://127.0.0.1:1/v1", protocolName="chat", authentication="none")],
         models=[dict(id="m", providerID="p", name="M", endpoint="http://127.0.0.1:1/v1",
                      model="x", protocolName="chat", authentication="none", maxOutput=4096,
                      contextLimit=100000, contextBudget=65536)])
    assert lib.dc_add_chat(store, b"chat", b"Context usage", b"")
    call(store, "chats.update", id="chat", field="model", value="m")
    lib.dc_close(store)
    first = read(root, "context.usage", chat="chat")
    assert first["ok"] and first["data"]["available"], first
    data = first["data"]
    assert data["window"] == 65536 and data["maximum"] == 100000, data
    assert data["outputReserve"] == 4096 and data["overheadReserve"] == 512, data
    assert data["inputBudget"] == 65536 - 4096 - 512, data
    assert data["source"] == "none" and "usedTokens" not in data, data
    write_trajectory(root, "chat", 1234, 56)
    second = read(root, "context.usage", chat="chat")
    data = second["data"]
    assert data["source"] == "provider-metrics" and data["usedTokens"] == 1234 and data["outputTokens"] == 56, data
    assert data["remainingTokens"] == 65536 - 1234, data
    assert data["usedPercent"] == 1234 * 10000 // 65536, data
    write_trajectory(root, "chat", 999, 10, kind="context.model.metrics")
    third = read(root, "context.usage", chat="chat")
    assert third["data"]["source"] == "none", "辅助摘要统计不得冒充主对话占用: %r" % (third,)
    # 主回合用量小表（desktop event 钩子写入）优先于轨迹；缺列回落轨迹。
    db = sqlite3.connect(root / "conversations.sqlite")
    db.execute("INSERT OR REPLACE INTO chat_context_usage(chat,input_tokens,output_tokens,updated) VALUES('chat',4321,12,7)")
    db.commit(); db.close()
    recorded = read(root, "context.usage", chat="chat")
    assert recorded["data"]["usedTokens"] == 4321 and recorded["data"]["updatedAt"] == 7, recorded
    assert recorded["data"]["remainingTokens"] == 65536 - 4321, recorded
    # 完整会话与历史压缩：完整会话取规范消息的启发式估算；压缩取已提交摘要。
    db = sqlite3.connect(root / "conversations.sqlite")
    db.execute("CREATE TABLE IF NOT EXISTS compaction_records(id INTEGER PRIMARY KEY,chat TEXT,source_hash TEXT,"
               "profile_hash TEXT,strategy TEXT,source_count INTEGER,summary TEXT,before_bytes INTEGER,"
               "after_bytes INTEGER,measure_kind TEXT,status TEXT,error TEXT,created INTEGER)")
    db.execute("INSERT INTO compaction_records(chat,source_hash,profile_hash,strategy,source_count,summary,"
               "before_bytes,after_bytes,status,created) VALUES('chat','h','p','semantic',3,?,4000,40,'committed',1)",
               ("压缩摘要" * 50,))
    db.commit(); db.close()
    composed = read(root, "context.usage", chat="chat")
    data = composed["data"]
    # 空会话（未发消息）完整会话估算为 0；非空会话由实窗与运行路径覆盖。
    assert data["fullTokens"] == 0, composed
    assert data["compaction"]["active"] is True and data["compaction"]["tokens"] > 0, composed
    assert data["compaction"]["sourceMessages"] == 3 and data["compaction"]["beforeBytes"] == 4000, composed
    if sys.platform == "darwin":
        # 图标只省去两项详情计算，不能改变已用量、窗口大小或来源。
        indicator = read(root, "context.usage", chat="chat", indicatorOnly=True)
        assert indicator["ok"] and indicator["data"] == {
            k:v for k,v in data.items() if k not in ("fullTokens","compaction")
        }, indicator
        assert read(root, "context.usage", chat="chat", indicatorOnly=False) == composed
        assert not read(root, "context.usage", chat="chat", indicatorOnly="true")["ok"]
        print("PASS indicator-only view, unchanged budget, full details and typed flag")
    empty_compaction = read(root, "context.usage", chat="chat")["data"]["compaction"]
    assert empty_compaction["active"] is True
    sqlite3.connect(root / "conversations.sqlite").execute("DELETE FROM compaction_records").connection.commit()
    cleared = read(root, "context.usage", chat="chat")["data"]["compaction"]
    assert cleared["active"] is False, cleared
    missing = read(root, "context.usage", chat="absent")
    assert missing["ok"] and not missing["data"]["available"], missing
    invalid = read(root, "context.usage", chat="")
    assert not invalid["ok"], invalid
    print("PASS context.usage window(from contextBudget/contextLimit), reserves, main-turn provider usage only, absent and invalid")
