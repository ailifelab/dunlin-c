"""只读投影合成记录。策略来源与人工批准来源各自独立，未登记值和敏感文本均不得输出。"""
from contextlib import closing
import hashlib
import os
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_grants import Fixture, chats, tool

assert sys.platform == "darwin"
for arg in sys.argv[1:]:
    p = Path(arg).resolve(strict=True)
    print(hashlib.sha256(p.read_bytes()).hexdigest(), p.name, flush=True)
with tempfile.TemporaryDirectory(prefix="audit-") as temp, closing(Fixture(Path(temp))) as fixture:
    os.environ.update(fixture.env)
    with fixture.writer() as (_, store):
        chats(store)
    with fixture.sql() as db:
        db.execute("CREATE TABLE IF NOT EXISTS grant_risk_v2(grant_id INTEGER PRIMARY KEY,risk TEXT,rule TEXT,"
                   "via TEXT,model TEXT,decision TEXT,reason TEXT,downgraded INTEGER,at INTEGER)")
        for index, risk, rule, source, decision in [
            (1, "workspace-write", "workspace-nofollow-parent", "host_policy", "allow"),
            (2, "workspace-write", "workspace-nofollow-parent", "host_envelope", "mode-policy"),
            (3, "host-effect", "sensitive-target", "host_envelope", "mode-policy"),
            (4, "PRIVATE-risk", "PRIVATE-rule", "PRIVATE-source", "PRIVATE-decision"),
            (5, "readonly", "mcp-resource-catalog", "host_policy", "allow"),
            (6, "system-effect", "unverified-path", "model_review", "ask"),
        ]:
            tool(db, index, "a", "write_file" if index != 5 else "PRIVATE-tool",
                 "denied" if index in (3, 4, 6) else "expired")
            db.execute("INSERT INTO grant_risk_v2 VALUES(?,?,?,?,'PRIVATE-model',?,'PRIVATE-reason',0,1700000000000)",
                       (index, risk, rule, source, decision))
        tool(db, 7, "a", "read_file", "expired")
    rows = fixture.call("grant-list", "a", "history")["grants"]
    assert len(rows) == 7
    indexed = {r["id"]: r for r in rows}
    for key, row in indexed.items():
        assert fixture.call("grant-show", "a", key) == dict(row, identity="local")
        assert {"model", "reason", "decision", "arguments", "approvedBy"}.isdisjoint(row)
        if key in (4, 7):
            assert {"riskClass", "rule", "policySource"}.isdisjoint(row)
    assert indexed[1]["riskClass"] == indexed[2]["riskClass"] == "workspace-write"
    assert indexed[1]["policySource"] == indexed[1]["via"] == "host_policy"
    assert indexed[2]["policySource"] == "host_envelope" and "via" not in indexed[2]
    assert indexed[3]["rule"] == "sensitive-target" and not indexed[3]["allowed"]
    assert indexed[5]["rule"] == "mcp-resource-catalog" and indexed[5]["tool"] == "other"
    assert indexed[6]["policySource"] == "model_review" and "via" not in indexed[6]
    fixture.call("grant-show", "b", 1, code=1)
    print("PASS 7 projected grant records, separate policy and approver, cross-chat refusal, unknown values omitted")
