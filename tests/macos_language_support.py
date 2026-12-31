"""独立 Swift 宿主链接生产语言表，动态断言继续走真实取词与插值逻辑。"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SIMPLIFIED = ["-AppleLanguages", "(zh-Hans)"]


def language_bridge(out, env=None):
    include = out / "dunlin_languages.inc"
    obj = out / "macos_language.o"
    subprocess.run([sys.executable, "-B", ROOT / "scripts/compile-macos-languages.py", include],
                   env=env, check=True)
    flags = ["-fsanitize=address"] if os.environ.get("QA20_ASAN") == "1" else []
    subprocess.run(["xcrun", "clang", "-std=c11", "-mmacosx-version-min=26.0", "-Wall", "-Wextra", "-Werror", *flags,
                    "-I", ROOT / "include", "-I", out, "-c", ROOT / "modules/desktop_language/macos.c",
                    "-o", obj], env=env, check=True)
    src = ROOT / "dunlin-copilot/macos/Sources"
    return ["-I", src / "CDesktop", "-I", ROOT / "include", src / "DunlinApp/App/AppLanguage.swift", obj]


def static_labels(source):
    # 仅供源码位置断言。只解析无插值的静态入口，不改待编译的源码，缺键即失败。
    labels = json.loads((ROOT / "catalogs/languages/zh-Hans.json").read_text())["messages"]
    return re.sub(r'appText\("([a-z0-9_.-]+)"\)',
                  lambda m: json.dumps(labels[m[1]], ensure_ascii=False), source)


def swift_label(label):
    # 用旧断言中的原文定位取词调用，仅提取被测源码，不改写其执行路径。
    messages = json.loads((ROOT / "catalogs/languages/zh-Hans.json").read_text())["messages"]
    keys = [k for k, v in messages.items() if v == label and not k.startswith(("command.", "feedback."))]
    assert len(keys) == 1, (label, keys)
    return f'appText("{keys[0]}")'
