"""从手工能力表回查两端入口、服务、命令分组，并独立从调用点反查遗漏。"""
from collections import defaultdict
import csv
from functools import lru_cache
import io
import re

from routing import BASE, CLI, HERE, COMMANDS, check, dispatch, groups, word

MAC = BASE / "dunlin-copilot/macos/Sources/DunlinApp"
GTK = BASE / "dunlin-copilot/linux"
MATRIX = HERE / "matrix.psv"
KINDS = "同链 部分 缺命令 命令独有 分端 接线 分工 宿主 原生 系统 范围外 Compact".split()
HEAD = "id 判断 操作 桌面命令 Swift GTK 共享服务或边界 实际差异与约束 复验".split()
PINNED = {}


def rel(p):
    return str(p.relative_to(BASE))


@lru_cache(maxsize=None)
def source(p):
    if p in PINNED:
        return PINNED[p].decode("utf-8")
    return p.read_text(encoding="utf-8")


def candidates():
    # 按定义、分派和调用顺序优先定位实现，避免先命中 SDK 声明。
    pool = PINNED if PINNED else (f for d in ("desktop", "modules") for f in (BASE / d).rglob("*"))
    return sorted((f for f in pool if rel(f).startswith(("desktop/", "modules/"))
                   if f.suffix in (".c", ".inc", ".h", ".m") and "tests" not in f.parts),
                  key=lambda p: (p.suffix == ".h", p.name in ("reader.c", "reader.inc"), str(p)))


class Locator:
    def __init__(self):
        mac = [f for f in PINNED if MAC in f.parents and f.suffix == ".swift"] if PINNED else list(MAC.rglob("*.swift"))
        gtk = [f for f in PINNED if f.parent == GTK and f.suffix == ".c"] if PINNED else list(GTK.glob("*.c"))
        self.front = {"Swift": {f.stem: f for f in mac}, "GTK": {f.stem: f for f in gtk}}
        check(len(self.front["Swift"]) == len(mac) and len(self.front["GTK"]) == len(gtk),
              "GUI 出现同名文件，请改用全路径")
        self.services = candidates()
        self.files = set()

    @lru_cache(maxsize=None)
    def locate(self, part, ref):
        fname, sep, symbol = ref.partition("@")
        if part in self.front:
            check(sep and fname in self.front[part], part + " 入口不可定位 " + ref)
            files = [self.front[part][fname]]
        elif sep:
            f = BASE / fname
            check(f in PINNED if PINNED else f.resolve() == f and BASE in f.resolve().parents and f.is_file(),
                  "未知路径 " + fname)
            files = [f]
        else:
            files, symbol = self.services, ref
        check(symbol and len(symbol) >= 3, "不可定位的符号 " + ref)
        for f in files:
            body = source(f)
            if symbol not in body:
                continue
            if not sep:
                if symbol.startswith("dc_"):
                    m = re.search(r"(?m)^[a-zA-Z_][\w *]*\b" + re.escape(symbol) + r"\s*\(", body)
                else:
                    m = re.search('"' + re.escape(symbol) + '"', body)
                if not m:
                    continue
                offset = m.start()
            else:
                offset = body.index(symbol)
            self.files.add(f)
            return dict(file=rel(f), line=body.count("\n", 0, offset) + 1, symbol=symbol)
        raise ValueError("无对应锚点 " + part + " " + ref)


def matrix(text, examples_list, locator):
    parsed = csv.DictReader(io.StringIO(text), delimiter="|", quoting=csv.QUOTE_NONE)
    check(parsed.fieldnames == HEAD, "表头不符")
    rows = {}
    covered = set()
    failures = []
    for row in parsed:
        check(set(row) == set(HEAD) and all(row.values()), "空列或分隔符异常 " + str(row))
        code = row["id"]
        check(re.fullmatch("[A-K][0-9]{2}", code) and code not in rows, "编号重复或无效 " + code)
        check(row["判断"] in KINDS and len(row["复验"]) >= 10 and len(row["实际差异与约束"]) >= 10,
              "分类或验收判据不完整 " + code)
        names = [] if row["桌面命令"] == "-" else row["桌面命令"].split()
        check(len(set(names)) == len(names), code + " 命令重复")
        covered.update(names)
        links = {}
        for part in ("Swift", "GTK", "共享服务或边界"):
            links[part] = []
            for ref in row[part].split():
                if ref == "-":
                    continue
                try:
                    links[part].append(locator.locate(part, ref))
                except ValueError as exc:
                    failures.append(code + " " + str(exc))
        check(row["共享服务或边界"] != "-" and (row["判断"] in ("宿主", "Compact") or
              row["Swift"] != "-" or row["GTK"] != "-"), "缺少界面或契约 " + code)
        rows[code] = dict(kind=row["判断"], action=row["操作"], commands=names, anchors=links,
                          contract=row["实际差异与约束"], acceptance=row["复验"],
                          parity="not_applicable" if row["判断"] in ("范围外", "系统", "Compact", "原生", "宿主")
                          else "unverified")
    names = {row[2] for row in examples_list}
    if covered != names:
        failures.append("没有归类 " + str(sorted(names - covered)) + " 无样例 " + str(sorted(covered - names)))
    check(not failures, "\n".join(failures))
    return rows


def split_scope(body, begin, end):
    start = body.index(begin)
    return body[start:body.index(end, start) if end else len(body)]


def comparisons(text):
    return set(re.findall(r'\bstrcmp\(cmd,\s*"([-a-z]+)"\)', text))


def discover(main, options, registry, features, specs):
    ordered = ['if(!strcmp(cmd,"chat"))', 'if(!strcmp(cmd,"queue-send")', 'group=desktop_group(cmd)',
               'return desktop_manage(', 'if(!strcmp(cmd,"discover"))', 'fields=desktop_edit_fields(',
               'cli_desktop_update(', 'cli_desktop_owner(', 'cli_desktop_review(', 'return desktop_wait(',
               'return desktop_view(', 'return desktop_task(']
    positions = [main.index(k) for k in ordered]
    check(positions == sorted(positions), "主分派顺序变化，须查遮蔽")
    check("!strncmp(cmd,g->prefix[i],n)&&cmd[n]" in options and "group->update(target,cmd,count,args,revision,from_stdin" in options
          and "return g;" in options, "分组匹配或传参发生变化")
    check('g=cli_desktop_groups();g->help;g++' in main and 'g=cli_desktop_groups();g->update;g++' in options,
          "帮助或分派未遍历同一注册表")
    registered = dict(groups(registry))
    found = {
        "view": comparisons(main[positions[9]:positions[10]]),
        "task": comparisons(split_scope(options, "static int desktop_task(", None)),
        "edit": comparisons(split_scope(options, "static int desktop_edit_fields(", "static int task_field(")),
        "direct": comparisons(main[positions[0]:positions[1]] + main[positions[4]:positions[9]]),
        "delivery": comparisons(main[positions[1]:positions[2]])
    }
    by_group = defaultdict(set)
    for _, group, name, _ in specs:
        by_group[group].add(name)
    unwired = sorted(set(features) - set(registered))
    check(not set(registered) - set(features), "注册项缺函数")
    for name, body in features.items():
        planned = {"grants": ["grant-", "permission-", "shell-"], "search": ["web-search-"], "remote_settings": ["remote-host-"]}
        prefixes = registered.get(name, planned.get(name, [name + "-"]))
        words = set(re.findall(r'"([a-z][-a-z]+)"', body))
        exact = {p for p in prefixes if not p.endswith("-")}
        vocabulary = {x for x in words if not x.endswith("-") and
                      any(x.startswith(p) if p.endswith("-") else x == p for p in prefixes)}
        if name == "knowledge":
            vocabulary.update("knowledge-" + k for k in re.findall(r'\{"([a-z-]+)","[^"]+",CLI_KB_', body))
        if name == "prefs":
            suffixes = re.findall(r'strcmp\(action,"([a-z-]+)"\)', body)
            vocabulary.update(p + suffix for p in prefixes if '"' + p + '"' in body for suffix in suffixes)
        if name == "credentials" and "provider-key" in exact:
            # provider-key 是精确注册后进入的缺省轮换分支，代码里没有二次 strcmp。
            check('model?"models":"providers"' in body and "cli_key_commit(" in body, "缺凭据写入路径")
            vocabulary.add("provider-key")
        check(not exact - vocabulary, "注册项无实现标识 " + name + " " + str(exact - vocabulary))
        found[name] = vocabulary
    check(set(by_group) == set(found), "样例分组不全 " + str(set(found) ^ set(by_group)))
    for name, names in found.items():
        check(names == by_group[name], name + " 未列 " + str(sorted(names - by_group[name])) +
              " 缺实现 " + str(sorted(by_group[name] - names)))
        for cmd in names:
            route = dispatch(cmd, name, registry)
            check(route == ("unwired" if name in unwired else name), cmd + " 被更早的分派遮蔽 " + route)
    return unwired


def features_from_tree():
    features = {}
    pool = [p for p in PINNED if p.parent == CLI and p.match("desktop_*.inc")] if PINNED else CLI.glob("desktop_*.inc")
    for p in sorted(pool):
        body = source(p)
        for name in re.findall(r'static const char \*cli_(\w+)_help\(void\)', body):
            check(p.name == "desktop_" + name + ".inc" and "cli_" + name + "_update(" in body,
                  "帮助函数缺配对分派 " + name)
            features[name] = body
    return features


def gui_calls(locator):
    # 这是增量审计的可重现下界。字面操作和直调入口可反查，动态拼接、原生手势另由手工表验。
    token = re.compile(r'"([a-z][a-zA-Z_0-9]*(?:\.[a-zA-Z0-9_-]+)+)\\?"')
    # 归档复核只追踪当轮人工核对过的名称，仍要求能在归档 GUI 中逐个定位。
    # 工作树检查则从全部服务扫描候选，以发现新增入口。
    if PINNED:
        service_ops = {key for line in source(HERE / "surfaces.txt").splitlines()
                       if not line.startswith("#") for key in line.split()[1:]}
    else:
        service_ops = {key for f in locator.services for key in token.findall(source(f))}
    functions = re.compile(r"\b(dc_\w+)\s*\(")
    result = defaultdict(dict)
    for front, paths in locator.front.items():
        for f in sorted(paths.values()):
            text = source(f)
            for matcher in (token, functions):
                for m in matcher.finditer(text):
                    op = m.group(1)
                    if matcher is token and op not in service_ops:
                        continue
                    result[op].setdefault(front, {}).setdefault(rel(f), text.count("\n", 0, m.start(1)) + 1)
    return dict(sorted(result.items()))


def reverse_check(plan, calls, rows):
    labels = {}
    for line in plan.splitlines():
        if not line or line.startswith("#"):
            continue
        code, *keys = line.split()
        check(keys and (code in rows or code in ("事件", "标识", "基础")), "未知前端类别 " + code)
        for key in keys:
            check(key not in labels, "前端归属重复 " + key)
            labels[key] = code
    check(set(labels) == set(calls), "前端增删，须重新核对 " + str(sorted(set(calls) ^ set(labels))))
    return {k: dict(owner=labels[k], locations=v) for k, v in calls.items()}


def link(f, symbol):
    text = source(f)
    check(symbol in text, "入口缺失 " + rel(f) + " " + symbol)
    return dict(file=rel(f), line=text.count("\n", 0, text.index(symbol)) + 1, symbol=symbol)


def entry_path(group, name):
    # 顶层同名 permissions 在一参读取和两参写入时命中不同分支。
    top = CLI / "main.c"
    opt = CLI / "desktop_options.inc"
    if group == "view":
        return [link(top, "return desktop_view("), link(opt, "static int desktop_view(")]
    if group == "edit":
        return [link(opt, "static int desktop_edit_fields("), link(CLI / "desktop_settings.inc", "cli_desktop_update(")]
    if group == "task":
        return [link(opt, "static int desktop_task("), link(CLI / "desktop_providers.c", "Json *cli_desktop_command(")]
    if group == "direct":
        f, key = {"discover": ("desktop_owner.c", "cli_desktop_discover("),
                  "chat": ("desktop_dialog.inc", "cli_desktop_chat("), "owner": ("desktop_owner.c", "cli_desktop_owner("),
                  "wait": ("desktop_providers.c", "cli_desktop_wait("), "review": ("desktop_providers.c", "cli_desktop_review(")}[name]
        return [link(top, 'if(!strcmp(cmd,"' + name + '"))'), link(CLI / f, key)]
    if group == "delivery":
        return [link(top, "cli_desktop_delivery("), link(CLI / "desktop_delivery.inc", "cli_desktop_delivery(")]
    f = CLI / ("desktop_" + group + ".inc")
    return [link(f, "cli_" + group + "_help("), link(f, "cli_" + group + "_update(")]


def command_paths(specs, table, registry, records, read):
    matched, index, bars = {}, {}, {}
    for item in records:
        matched[item["spec"]] = item
    for i, raw in enumerate(COMMANDS.read_text().splitlines(), 1):
        if raw and not raw.startswith(("#", "[")):
            bars[raw.split(" ", 1)[1] if raw.startswith("@") else raw] = i
    for platform, group, name, spec in specs:
        keys = [k for k, row in table.items() if name in row["commands"]]
        evidence = matched.get(spec)
        current = dispatch(name, group, registry)
        closest = "未测"
        if evidence:
            end = evidence.get("pty", evidence["pipe"])
            closest = end["boundary"]
        if name not in index:
            index[name] = dict(rows=keys, examples=[],
                               held=[arg for arg in read["held_ok"] if word(arg.split()) == name],
                               blocked=[arg for arg in read["failed"] if word(arg.split()) == name])
        index[name]["examples"].append(dict(spec=spec, group=group, target=platform, dispatch=current,
            code=entry_path(group, name), line=bars[spec], observed=closest,
            help=evidence["help"] if evidence else None, route_then=evidence["route"] if evidence else None,
            state=evidence["status"] if evidence else "unverified"))
    return dict(sorted(index.items()))


def chains():
    # 这里专查会改变参数含义的入口。保留路径索引，不将出现一个函数名当成接线成功。
    c = lambda name: CLI / ("desktop_" + name + ".inc")
    p = CLI / "desktop_providers.c"
    owner = CLI / "desktop_owner.c"
    svc = BASE / "modules/native_task_service/service.c"
    kernel = BASE / "desktop/desktop.c"
    data = {
        "B01": [(owner, "dc_native_service_open_modes("), (owner, "dc_native_service_take("),
                (owner, "dc_native_service_finish_with_diagnostic(")],
        "B03": [(CLI/"main.c", '"--reference"'), (c("turn"), "dc_turn_parse("), (p, "cli_attach_turn("),
                (svc, "invalid_turn_input"), (owner, '"desktop_turn_input"'), (kernel, "command_turn_inputs("),
                (kernel, "dc_project_references(project,selected_context")],
        "B04": [(CLI/"main.c", '"--reinclude"'), (c("turn"), '"reinclude"'), (kernel, '"reinclude"')],
        "B07": [(c("options"), 'params,"approval"'), (owner, "force_review="),
                (owner, "dc_native_service_review_begin("), (p, "int cli_desktop_review(")],
        "C04": [(CLI/"main.c", "read_stdin_text("), (c("delivery"), "cli_delivery_confirm("),
                (c("delivery"), "desktop_input("), (c("delivery"), '"delivery"')],
        "D06": [(c("plans"), "cli_plans_approve("), (c("collab"), "cli_collab_approve("),
                (c("history"), "dc_approval_waiting_for_user("), (kernel, "desktop_terminal_review")],
        "E08": [(c("probe"), "cli_desktop_acquire("), (c("probe"), "no_key=")],
        "G01": [(c("history"), '"argumentBytes"'), (c("history"), '"resultBytes"')],
        "H04": [(c("plugins"), '"plugin-commands"'), (c("plugins"), '"plugin-run"')],
    }
    return {k: [link(f, token) for f, token in v] for k, v in data.items()}
