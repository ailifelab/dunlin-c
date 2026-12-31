"""只对私有目录里的合成本地记录批量停止，检查上下限和末项预检。"""
import hashlib
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import permissions as q


def limits(f):
    keys = [("ab"[i % 2], "bound-%02d" % i) for i in range(51)]
    with f.writer() as (_, s):
        q.grants.chats(s)
        for chat, key in keys:
            # 这里的绑定声明了存储句柄和到期时间的完整宽度。
            assert q.grants.sdk.dc_remote_account_record(
                s, key.encode(), chat.encode(), b"PRIVATE-label",
                b"https://127.0.0.1:1/not-contacted", int(time.time()) + 3600)
    with f.writer():
        pass

    def batch(length):
        return ["grant-revoke-batch", *(arg for chat, key in keys[:length] for arg in ("local", chat, key, 0))]

    def attempts(key):
        return f.view("grants.platform.attempts", id=key)

    f.call(*batch(1), code=64)
    f.call(*batch(51), code=64)
    # 最后一项代次错误时必须在首个提示前失败，不能对前 49 项进行写入。
    f.review(*batch(50)[:-1], 1, word=(), code=1)
    assert all(attempts(key) == [] for _, key in keys)
    q.log("PREFLIGHT", "1/51 rejected", "stale #50", "0 attempts")
    result = f.review(*batch(50), word=("stop",) * 50)
    assert not result["stopped"] and result["remaining"] == 0
    done = result["results"]
    assert [(r["chat"], r["id"]) for r in done] == keys[:50]
    assert all(r["generation"] == 1 and r["localOnly"] and not r["remoteConfirmed"] for r in done)
    with f.writer():
        pass
    for chat, key in keys[:50]:
        entry, = attempts(key)
        assert entry["state"] == "needs_user" and entry["generation"] == 1
    assert not attempts(keys[-1][1])
    for chat, key in (keys[0], keys[49], keys[50]):
        readback = f.call("grant-attempts", chat, key)
        assert readback["attempts"] == attempts(key)
        assert readback["generation"] == (0 if key == keys[50][1] else 1)
    q.log("BATCH", "50 individual confirmations", "50 local-only", "51st untouched", "reopened")


if __name__ == "__main__":
    before = q.identity()
    q.log("BEGIN", sys.argv, before, hashlib.sha256(Path(__file__).read_bytes()).hexdigest())
    with q.trace():
        q.grants.run_cases([limits])
    assert before == q.identity()
    q.log("PASS", "batch_limits")
