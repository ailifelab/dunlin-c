"""私有合成身份和本地套接字，只复用确认变更与错误回执的测试。"""
import hashlib
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import permissions as q


if __name__ == "__main__":
    before = q.identity()
    q.log("BEGIN", sys.argv, before, hashlib.sha256(Path(q.grants.__file__).read_bytes()).hexdigest())
    with q.trace():
        q.grants.run_cases([q.grants.changes, q.grants.owner_receipts])
    assert before == q.identity()
    q.log("PASS", "edges")
