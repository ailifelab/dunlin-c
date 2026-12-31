#!/usr/bin/env python3
"""把独立语言包校验后嵌入桌面 C 库和独立 Command。运行时没有文件搜索路径。"""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import plistlib
import re
import tempfile

CODES = ("en", "zh-Hans", "zh-Hant", "es")
# 仅允许语言名变化。界面翻译不能向模型注入额外指令或授权。
REPLY_LANGUAGES = dict(zip(CODES, ("English", "Simplified Chinese", "Traditional Chinese", "Spanish")))
SLOT = re.compile(r"\{[0-9]+\}")
FORMAT = re.compile(r"%%|%[-+ #0]*(?:[0-9]+|\*)?(?:\.(?:[0-9]+|\*))?(?:hh|ll|[hljztL])?[diuoxXfFeEgGaAcsp]")
UNSAFE = re.compile(r"[\x00-\x08\x0b-\x1f\x7f-\x9f\u200e\u200f\u202a-\u202e\u2066-\u2069\ufffd\u2047]")
UNEXPECTED_FORMAT = re.compile(r"%(?:\d+\$)?[-+#0*]*(?:\d+|\*)?(?:\.(?:\d+|\*))?(?:hh|ll|[hljztL])?[A-Za-z%@]")
COMMAND_TOKEN = re.compile(
    r"(?<![A-Za-z0-9_])(?:--[a-z][a-z-]*|/[a-z]+|[a-z]+(?:-[a-z]+)+|\[[yYnN]/[yYnN]\]|"
    r"[A-Z_][A-Z_0-9]+)(?![A-Za-z0-9_])"
)
# 这些词在帮助句子里是自然语言，并非可执行命令、参数或确认键。
PROSE = {"provider-returned", "host-assigned", "terminal-approved", "owner-only",
         "sign-in", "signed-in", "follow-up", "read-only", "six-hour", "ALL", "FIFO", "H1", "UI"}


def unique(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"重复键 {key}")
        result[key] = value
    return result


def read(path):
    return json.loads(path.read_text("utf8"), object_pairs_hook=unique)


def check(value):
    if not isinstance(value, str) or not value.strip() or UNSAFE.search(value):
        raise ValueError(f"空词条或非法控制符 {value!r}")
    return value


def formats(text):
    if "%" in FORMAT.sub("", text):
        raise ValueError(f"不支持的格式 {text!r}")
    return FORMAT.findall(text)


def check_commands(directory, aliases, signatures):
    # 原始常量同时定义机器诊断和 C 调用点的参数契约，不能只让译文与清单互证。
    found = set()
    for line in (directory / "command.inc").read_text("utf8").splitlines():
        if not line.startswith("#define CLI_ORIGINAL_"):
            continue
        _, symbol, literal = line.split(" ", 2)
        source = check(json.loads(literal.replace("\\?", "?")))
        if symbol in found:
            raise ValueError(f"重复命令常量 {symbol}")
        found.add(symbol)
        if symbol.startswith("CLI_ORIGINAL_help_"):
            # 帮助按行通过 fputs 输出。纯命令语法允许直接使用原行。
            if "\n" not in source[:-1]:
                continue
            raise ValueError(f"命令帮助不能跨行 {symbol}")
        if source not in aliases or formats(source) != signatures.get(aliases[source], []):
            raise ValueError(f"命令原文缺失或格式与调用点不符 {symbol}")
    if not found:
        raise ValueError("未找到 Command 原文")


def command_tokens(source):
    # 只匹配完整的说明性短语。同名命令、选项和语法中的连字符仍须逐字比对。
    for phrase in ("Please re-enter this line", "on non-terminal stdin", "the whole-turn cap",
                   "For per-call review", "Show provider-supplied public reasoning"):
        source = source.replace(phrase, phrase.replace("-", " "))
    return Counter(v for v in COMMAND_TOKEN.findall(source) if v not in PROSE)


def quote(value):
    # 保留 UTF-8，避免 C11 对连续问号作三字符组替换。
    return json.dumps(check(value), ensure_ascii=False).replace("?", "\\?")


def load_packs(directory):
    manifest = read(directory / "manifest.json")
    if set(manifest) != {"sources", "formats"}:
        raise ValueError("语言清单字段无效")
    aliases = manifest["sources"]
    signatures = manifest["formats"]
    check_commands(directory, aliases, signatures)
    packs = {}
    names = []
    for code in CODES:
        pack = read(directory / (code + ".json"))
        if set(pack) != {"code", "name", "messages"} or code != pack["code"]:
            raise ValueError(f"{code} 语言包格式或代码无效")
        names.append(check(pack["name"]))
        messages = pack["messages"]
        if not isinstance(messages, dict) or not messages:
            raise ValueError(f"{code} 缺少词条")
        preference = f"Reply in {REPLY_LANGUAGES[code]} unless the user explicitly requests another language. "
        if messages.get("model.reply_preference") != preference:
            raise ValueError(f"{code} 回复语言必须遵守用户明确指定的语言，不允许添加额外指令")
        base = packs.get("en", messages)
        if messages.keys() != base.keys():
            raise ValueError(f"{code} 缺少或多余的键 {sorted(messages.keys() ^ base.keys())[:8]}")
        for key, value in messages.items():
            if not re.fullmatch("[a-z][a-z0-9_.-]*", key):
                raise ValueError(f"非法词条键 {key}")
            if Counter(SLOT.findall(check(value))) != Counter(SLOT.findall(base[key])):
                raise ValueError(f"{code} {key} 插值参数不匹配")
            if code in ("en", "es") and re.search(r"[㐀-䶿一-鿿]", value):
                raise ValueError(f"{code} {key} 含未翻译的中文")
            if key in signatures and formats(value) != signatures[key]:
                raise ValueError(f"{code} {key} 格式参数不匹配")
        packs[code] = messages
    for key, original in packs["zh-Hans"].items():
        if key not in signatures:
            # 界面文案允许百分比，但不能无故引入 printf 格式或未替换的格式符。
            expected = Counter(UNEXPECTED_FORMAT.findall(original))
            for code, pack in packs.items():
                if Counter(UNEXPECTED_FORMAT.findall(pack[key])) != expected:
                    raise ValueError(f"{code} {key} 意外的格式符")
    keys = sorted(packs["en"])
    index = {key: i for i, key in enumerate(keys)}
    if not aliases or not set(aliases.values()) <= index.keys() or not signatures.keys() <= index.keys():
        raise ValueError("语言清单引用未知键")
    for source, key in aliases.items():
        if not key.startswith("command."):
            continue
        expected = command_tokens(source)
        command = re.match(r"^  ([a-z][a-z0-9-]*) (?=\[|[A-Z])", source)
        choices = re.findall(r"(?<![-a-zA-Z])[a-z][a-z0-9_-]*(?:\|[a-z][a-z0-9_-]*)+(?![-a-zA-Z])", source)
        for code, pack in packs.items():
            # 保留帮助里可直接输入的命令名，尤其是无连字符的小写命令。
            if command and key.startswith("command.help_") and not pack[key].startswith(command[0]):
                raise ValueError(f"{code} {key} 改动命令名 {command[1]}")
            if any(choice not in pack[key] for choice in choices) or pack[key].count("|") != source.count("|"):
                raise ValueError(f"{code} {key} 改动可选参数或命令分隔符")
            if source.startswith("  --language CODE"):
                options = re.findall(r"\b(?:system|en(?:-[A-Za-z]+)?|zh-[A-Za-z]+|es)\b", pack[key])
                if options != ["system", *CODES]:
                    raise ValueError(f"{code} {key} 支持的语言与实际选项不符")
            missing = expected - command_tokens(pack[key])
            if missing:
                raise ValueError(f"{code} {key} 缺少命令或参数 {list(missing)}")
    return packs, names, index, aliases


def build(directory):
    packs, names, index, aliases = load_packs(directory)
    keys = sorted(index)
    lines = ["/* 由语言配置生成，修改 catalogs/languages 下的源文件。 */"]
    for i, code in enumerate(CODES):
        lines.append(f"enum {{ LANG_{code.upper().replace('-', '_')} = {i} }};")
    for name, values in (("codes", CODES), ("names", names)):
        lines.append(f"static const char *const language_{name}[] = {{" + ",".join(map(quote, values)) + "};")
    lines.append("typedef struct { const char *name; size_t row; } language_entry;")
    lines.append(f"static const char *const language_values[][{len(CODES)}] = {{")
    for key in keys:
        lines.append("    {" + ",".join(quote(packs[c][key]) for c in CODES) + "},")
    lines.append("};")
    for name, rows in (("keys", index), ("sources", {k: index[v] for k, v in aliases.items()})):
        lines.append(f"static const language_entry language_{name}[] = {{")
        for item, row in sorted(rows.items()):
            lines.append(f"    {{{quote(item)}, {row}}},")
        lines.append("};")
    # 原始回执的语法独立于显示译文。只允许有边界的槽位，不能把用户文本解释为格式串。
    feedback = read(directory / "feedback.json")
    expected = {k for k in index if k.startswith("feedback.") and SLOT.search(packs["zh-Hans"][k])}
    if not expected or feedback.keys() != expected:
        raise ValueError("回执格式清单与语言包不一致")
    lines.append("typedef struct { size_t row; const char *fields; const char *parts[6]; } feedback_pattern;")
    lines.append("static const feedback_pattern language_feedback[] = {")
    for key, pattern in feedback.items():
        fields = check(pattern["fields"])
        raw = check(pattern["source"])
        parts = SLOT.split(raw)
        slots = ["{" + str(i) + "}" for i in range(len(fields))]
        if (not re.fullmatch("[ictlpr]{1,5}", fields) or SLOT.findall(raw) != slots
                or Counter(slots) != Counter(SLOT.findall(packs["zh-Hans"][key]))
                or not all(parts[1:-1]) or (not parts[0] and fields[0] not in "lr")
                or "\n" in raw or set(pattern) != {"source", "fields"}):
            raise ValueError(f"{key} 的回执字段或边界有误")
        # 首尾允许空字符串，中间的分隔符（冒号、空格等）保留原字节。
        literals = ",".join(json.dumps(part, ensure_ascii=False).replace("?", "\\?") for part in parts)
        lines.append(f"    {{{index[key]}, {quote(fields)}, {{{literals}}}}},")
    lines.append("};")
    return ("\n".join(lines) + "\n").encode("utf8")


def update(path, data):
    if path.exists() and path.read_bytes() == data:
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as tmp:
        tmp.write(data)
    os.replace(tmp.name, path)


def system_resources(directory, output):
    # 隐私弹窗由系统按应用首选语言生成，在窗口出现前也能读取；不触发权限申请。
    packs, _, _, _ = load_packs(directory)
    for code, messages in packs.items():
        info = {"NSSpeechRecognitionUsageDescription": messages["system.speech_usage"]}
        update(output / (code + ".lproj") / "InfoPlist.strings", plistlib.dumps(info, fmt=plistlib.FMT_BINARY))
    # 增量构建可能残留旧版英语资源。只清理与生成器完全一致的单项副本，保留其它资源。
    english = (output / "en.lproj" / "InfoPlist.strings").read_bytes()
    for code in ("en-US", "en-GB", "en-AU"):
        folder = output / (code + ".lproj")
        old = folder / "InfoPlist.strings"
        if folder.is_symlink() or old.is_symlink() or not old.is_file() or old.read_bytes() != english:
            continue
        old.unlink()
        if not any(folder.iterdir()):
            folder.rmdir()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--directory", type=Path, default=Path(__file__).resolve().parents[1] / "catalogs/languages")
    parser.add_argument("--resources", action="store_true", help="生成 macOS 系统权限说明，输出参数为资源目录")
    args = parser.parse_args()
    if args.resources:
        system_resources(args.directory, args.output)
    else:
        update(args.output, build(args.directory))


if __name__ == "__main__":
    main()
