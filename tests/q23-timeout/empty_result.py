"""只读检查零执行与未执行提案并存时，前台是否误导用户已有可复用的执行结果。"""
import sys
from check import OUT, read


if __name__ == "__main__":
    if not __debug__ or sys.platform != "darwin" or not sys.argv[1:]:
        raise SystemExit("需要 macOS、启用断言且指定证据批次。")
    conflicts = []
    for group in sys.argv[1:]:
        for fault in ("wire", "lock", "sync"):
            case = f"aux-{fault}-limited"
            d = read(OUT / (group + "-matrix") / case / "observation.json")
            first, second = d["snapshots"]
            assert first == second and d["result"]["status"] == "timeout"
            assert not any(e["kind"] == "tool.post_execute" for e in d["trace"])
            assert [item["stage"] for item in first["records"]] == (["not_executed"] if fault != "wire" else [])
            outcome, = first["outcomes"]
            text = outcome["text"]
            assert "已保存 0 次工具结果" in text
            assert ("1 次未执行" in text) == (fault != "wire")
            conflict = "依据已有结果继续" in text
            print(group, case, "fail" if conflict else "pass", text.splitlines()[-1], flush=True)
            if conflict:
                conflicts.append((group, case))
    assert not conflicts, conflicts
