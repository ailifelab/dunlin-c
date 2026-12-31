"""改动内存中的增量观察，确认不会把错误结果或临时界面状态算成通过。"""
import copy
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from recheck import CLI, REPORT, TAG, check, extra, read, restore, source


def main():
    restore()
    original = read(REPORT / "extra" / (TAG + ".json"))
    routes = read(REPORT / "routes" / (TAG + ".json"))
    registry = source(CLI / "desktop_features.inc")
    extra(original, registry, routes)
    changes = {
        "删除新增命令":lambda d: d["routes"].pop(),
        "删除辅助取消终端复查":lambda d: d["routes"][-1].pop("pty"),
        "将非终端拒绝改为通过":lambda d: d["routes"][-2]["pipe"].update(exit_code=0),
        "增量错身份获准":lambda d: d["cases"][1].update(exit_code=0),
        "漏测非空邻接":lambda d: d["cases"].pop(4),
        "漏掉已有邻居":lambda d: d["cases"][4]["reply"].update(rows=[]),
        "越界返回原文":lambda d: d["cases"][0]["reply"].update(body="原文"),
        "读出后改库":lambda d: d["cases"][0].update(changes=["conversations.sqlite"]),
        "失效游标未拒绝":lambda d: d["cases"][16].update(exit_code=0),
        "非支持模型竟然接受":lambda d: d["cases"][-1].update(exit_code=0),
    }
    for name, apply in changes.items():
        data = copy.deepcopy(original)
        apply(data)
        try:
            extra(data, registry, routes)
        except ValueError:
            continue
        raise ValueError("未拦截 " + name)
    print("增量反例全部拦截", len(changes), "、".join(changes))


if __name__ == "__main__":
    main()
