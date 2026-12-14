"""Check recorded native settings and workspace AX trees from the macOS navigation run."""
from pathlib import Path
import re
import sys


def static_texts(tree):
    return re.findall(r"^\d+ AXStaticText +(.+?) help=", tree, re.MULTILINE)


def check_sections(directory):
    general = (directory / "通用.ax").read_text()
    sidebar = general.split("AXStaticText    设置 help=", 1)[1].split("AXStaticText    Dunlin Copilot help=", 1)[0]
    names = re.findall(r"^\d+ AXButton +(.+?) +help=", sidebar, re.MULTILINE)
    assert "插件" in names and "语音与视频" in names, names
    titles = {"外观": "外观与皮肤", "商店与来源": "商店"}
    for name in names:
        snapshot = (directory / (name + ".ax")).read_text()
        body = snapshot.split("AXStaticText    Dunlin Copilot help=", 1)[1]
        assert static_texts(body)[0] == titles.get(name, name), name

    devices = (directory / "语音与视频.ax").read_text()
    for label in ("麦克风", "扬声器", "摄像头", "服务商"):
        help_text = "选择实时 AI 服务商" if label == "服务商" else "选择通话使用的" + label
        assert re.search(r"AXPopUpButton +%s .+ help=%s$" % (label, help_text), devices, re.MULTILINE), label

    destinations = {"agents.open": "Agent 协作", "tools.sidebar": "工具执行记录",
                    "project.list": "你的项目", "chat.archive-list": "已归档",
                    "chat.row.owned-short": "owned-short message 000"}
    for control, title in destinations.items():
        assert title in static_texts((directory / (control + ".ax")).read_text()), control
    print(f"Verified page contents for {len(names)} settings sections and {len(destinations)} sidebar destinations")


def check_plugin(snapshot):
    labels = static_texts(snapshot.read_text())
    assert labels.count("Owned settings") == 1 and "Content for settings" in labels, labels


if __name__ == "__main__":
    check_sections(Path(sys.argv[1]))
    check_plugin(Path(sys.argv[2]))
