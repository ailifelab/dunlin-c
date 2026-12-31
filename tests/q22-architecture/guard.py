"""守卫只读检查生产清单、实际依赖与 Mach-O 符号，不运行应用构建脚本。"""
from collections import Counter
import fnmatch
import hashlib
import json
from pathlib import Path
import re
import shlex
import shutil


MAC = "dunlin-copilot/macos"
KERNEL = {"ak_create", "ak_install", "ak_get", "ak_dispatch", "ak_destroy"}
COMPACT = {"ah_agent_run", "ah_agent_run_v2", "ah_agent_run_with_effects", "dl_tool_batch_run",
           "ahp_proposal", "ahp_responses", "ahp_ollama", "ahp_gemini", "ahp_anthropic",
           "dunlin_open_with_transports", "dunlin_turn_for_model", "dunlin_turn_with_coordinator",
           "dunlin_set_session_owner", "dunlin_protocol_proposal", "dunlin_chat_proposal"}
DESKTOP = {"dc_run_native_message_with_knowledge", "dc_run_message_with_live_permissions",
           "dc_model_credential_resolve", "dc_provider_catalog_find", "dc_agent_tool_policy"}
SDK_UNITS = {"hosts/agent-sdk/capabilities.c", "modules/agent_presentation/presentation.c",
             "modules/agent_policy/policy.c", "modules/model_credentials/credentials.c",
             "modules/provider_catalog/selection.c", "modules/identity/identity.c"}


def text(root, path):
    return (root / path).read_text(encoding="utf-8")


def uncomment(source):
    # 保留字符串内的路径及行号，注释中的旧示例不算代码。
    pattern = r'("(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\')|//[^\n]*|/\*.*?\*/'
    return re.sub(pattern, lambda m: m[1] or " " + "\n" * m[0].count("\n"), source, flags=re.S)


def includes(source):
    code = uncomment(source.replace("\\\n", ""))
    return [(i, m[1]) for i, line in enumerate(code.splitlines(), 1)
            if (m := re.match(r'^\s*#\s*(?:include|import)\s*[<"]([^>"]+)[>"]', line))]


def platform_edges(source):
    bad = re.compile(r"(?:^|/)(?:SwiftUI|UIKit|AppKit|Foundation|CoreFoundation|Security|"
                     r"CoreBluetooth|IOBluetooth|CoreGraphics|Qt\w*|QApplication|QWidget|"
                     r"gtk|rcl|rclcpp|ros|rosidl_runtime_c|bluetooth|libsecret)(?:/|$)")
    return [(line, h) for line, h in includes(source) if bad.search(h) or
            re.search(r"(?:^|/)(?:native_vault_\w+|desktop)\.h$", h)]


def expand(root, patterns):
    result = []
    for glob in patterns:
        if glob.startswith("/") or ".." in Path(glob).parts or "$" in glob:
            raise ValueError("unexpected manifest path " + glob)
        hits = sorted(str(p.relative_to(root)) for p in root.glob(glob) if p.is_file())
        if not hits:
            raise ValueError("missing manifest inputs " + glob)
        result.extend(hits)
    return result


def sdk_inputs(root, script):
    lines = script.replace("\\\n", " ")
    archives = re.findall(r"^archive\s+[\w-]+\s+([^\n]+)", lines, re.M)
    sources = expand(root, [x for line in archives for x in shlex.split(line, comments=True)])
    manifest = re.search(r"^for h in (.+?)\s*\ndo\b", lines, re.M)
    if not manifest or not archives:
        raise ValueError("unrecognized SDK manifest")
    headers = expand(root, ["include/dunlin/" + name + ".h" for name in shlex.split(manifest[1])])
    return sources, headers


def dependencies(mac, sources):
    # 让编译器解析宏、引号搜索路径和间接依赖。只生成依赖文本，不写入对象。
    groups = [[], []]
    for src in sources:
        groups[int(src.startswith("modules/config_yaml/"))].append(src)
    items = ""
    for units, extra in zip(groups, ([], ["-Ivendor/libyaml/include", "-include", "modules/config_yaml/build_config.h"])):
        if units:
            result = mac.run([mac.cc, *mac.flags, "-std=c11", "-MM", "-MT", "q22", *extra, *units],
                             cwd=mac.root)
            items += result.stdout.replace("\\\n", "")
    edges = {}
    for line in items.splitlines():
        if not line.startswith("q22:"):
            continue
        files = []
        for name in shlex.split(line[4:]):
            path = (mac.root / name).resolve()
            if path.is_relative_to(mac.root):
                files.append(str(path.relative_to(mac.root)))
        edges[files[0]] = files[1:]
    if set(edges) != set(sources):
        raise ValueError("incomplete clang dependency graph")
    return edges


def layer_edge(origin, dest):
    if origin.startswith("dunlin-compact/kernel/"):
        return not (dest.startswith("dunlin-compact/kernel/") or dest == "include/dunlin/compact/kernel.h")
    if dest.startswith(("dunlin-command/", "dunlin-copilot/", "desktop/")):
        return True
    if origin.startswith("dunlin-compact/") and dest.startswith("modules/"):
        return True
    return bool(re.match(r"include/dunlin/(?:desktop(?:_\w+)?|native_vault_\w+)\.h$", dest))


def private_exports(root, module):
    base = root / MAC / "Sources/CDesktop"
    headers = re.findall(r'\bheader\s+"([^"]+)"', uncomment(module))
    if not headers:
        raise ValueError("empty CDesktop module")
    # GuestAdmin.h 是桥接层自有声明，不得借此再导出其他层的私有头。
    result = []
    for entry in headers:
        path = (base / entry).resolve(strict=True)
        if path != base / "GuestAdmin.h" and not path.is_relative_to(root / "include/dunlin"):
            result.append(str(path.relative_to(root)))
    return sorted(result)


def ownership(root, source):
    # 私有头只记录真实边，不把 modules 内的宿主适配代码当作 SDK 自动装配的组件。
    edges = []
    for path in sorted((root / source).rglob("*")):
        if path.suffix not in (".c", ".h", ".inc", ".m") or path.name == "windows_main.c":
            continue
        for number, header in includes(path.read_text()):
            destination = (path.parent / header).resolve()
            if destination.is_relative_to(root / "desktop") and source != "desktop":
                target = str(destination.relative_to(root))
            elif destination.is_relative_to(root / "dunlin-compact") and re.search(
                    r"/(plugins|runtime|kernel)/", str(destination.relative_to(root))):
                target = str(destination.relative_to(root))
            elif header == "dunlin/desktop.h" and source == "modules":
                target = "include/" + header
            else:
                continue
            edges.append(f"{path.relative_to(root)}:{number} -> {target}")
    return edges


def layers(mac):
    root = mac.root
    stage = text(root, "scripts/stage-agent-sdk.sh")
    units, headers = sdk_inputs(root, stage)
    common = [p for p in units if p.startswith(("modules/", "hosts/"))]
    common += ["modules/tool_batch/scheduler.c"]
    core = expand(root, ["dunlin-compact/kernel/*.c", "dunlin-compact/runtime/*.c",
                         "dunlin-compact/plugins/**/*.c"])
    graph = dependencies(mac, core + common)
    bad = [f"{src} -> {dep}" for src, deps in graph.items() for dep in deps if layer_edge(src, dep)]
    mac.require(not bad, "CLANG-LAYERS", f"units={len(graph)} " + " ".join(bad))
    used = set(graph).union(*graph.values())
    wrong = [f"{file}:{line} -> {dep}" for file in sorted(used)
             for line, dep in platform_edges(text(root, file))]
    mac.require(not wrong, "PLATFORM-HEADERS", f"files={len(used)} " + " ".join(wrong))
    kernel = text(root, "dunlin-compact/kernel/kernel.c")
    mac.require({h for _, h in includes(kernel)} <= {"dunlin/compact/kernel.h", "string.h",
                "stdint.h", "stddef.h", "limits.h", "stdbool.h"}, "KERNEL-HEADERS")
    missing = sorted({d for src in common for d in graph[src] if d.startswith("include/dunlin/")
                      and not d.startswith("include/dunlin/compact/") and d not in headers})
    print("INTERNAL-BUILD-ONLY", *missing)
    exports = private_exports(root, text(root, MAC + "/Sources/CDesktop/module.modulemap"))
    mac.require(not exports, "CDESKTOP-PUBLIC", " ".join(exports))
    for name in ("modules", "desktop", "dunlin-command/src"):
        edges = ownership(root, name)
        print("INVENTORY", name, len(edges), "edges", len({s.split(":")[0] for s in edges}), "files")
        for edge in edges:
            print("EDGE", edge)
    presentation = [p for p in common if "Dunlin Copilot" in uncomment(text(root, p))]
    mac.require(not presentation, "SDK-PRODUCT-TEXT", " ".join(presentation))
    assembly(mac)


def assembly(mac):
    root = mac.root
    # 入口断言要求命令实际调用函数，注释和导入声明本身不算调用。
    calls = {
        MAC + "/Sources/DunlinApp/Workspace/WorkspaceStore.swift":
            ("dc_run_native_message_with_knowledge", "dc_run_message_with_live_permissions"),
        "dunlin-command/src/desktop_owner.c":
            ("dc_run_native_message_with_knowledge", "dc_run_message_with_knowledge"),
        "dunlin-command/src/main.c":
            ("dunlin_open", "dunlin_set_session_owner", "dunlin_turn_for_model"),
        "desktop/desktop.c":
            ("dunlin_open_with_transports", "dunlin_set_session_owner", "dunlin_turn_with_coordinator"),
        "dunlin-compact/runtime/runtime.c": ("ak_create", "ak_install", "ahp_proposal"),
    }
    for path, symbols in calls.items():
        code = uncomment(text(root, path))
        missing = [f for f in symbols if not re.search(r"\b" + f + r"\s*\(", code)]
        mac.require(not missing, "ENTRY-" + Path(path).name, "missing=" + ",".join(missing))
    entries = ("dunlin-command/src", MAC + "/Sources", "desktop")
    copies = []
    pattern = re.compile(r"\b(" + "|".join(sorted(COMPACT | KERNEL)) + r")\s*\([^;{}]*\)\s*\{")
    for base in entries:
        for p in (root / base).rglob("*"):
            if p.suffix not in (".c", ".inc", ".m", ".swift") or p.name == "windows_main.c":
                continue
            code = uncomment(p.read_text())
            if any(h.endswith(".c") and "dunlin-compact/" in h for _, h in includes(code)):
                copies.append(str(p.relative_to(root)))
            for m in pattern.finditer(code):
                # 跳过 if (f(...)) { ... } 这种使用返回值的正常调用点。
                if m[0].count("(") == m[0].count(")"):
                    copies.append(f"{p.relative_to(root)}:{m[1]}")
    mac.require(not copies, "NO-SECOND-CORE-DEFINITIONS", " ".join(copies))
    xcode = text(root, MAC + "/DunlinCopilot.xcodeproj/project.pbxproj")
    config = text(root, MAC + "/Configuration/Base.xcconfig")
    launcher = text(root, "scripts/build-macos-xcode.sh").replace("\\\n", " ")
    core_build = text(root, "scripts/build-macos-core.sh").replace("\\\n", " ")
    sdk = text(root, "scripts/stage-agent-sdk.sh").replace("\\\n", " ")
    manifest = text(root, "Makefile").replace("\\\n", " ")
    cmake = text(root, "CMakeLists.txt")
    flags = re.search(r"^OTHER_LDFLAGS\s*=\s*(.+)", config, re.M)
    required = ("-ldunlin-desktop", "-ldunlin", "-ldunlin-kernel")
    mac.require(flags and all(flags[1].split().count(f) == 1 for f in required) and
                "scripts/build-macos-xcode.sh core" in xcode and "scripts/build-macos-core.sh" in launcher and
                'DESKTOP_SDK="$DUNLIN_CORE_BUILD_DIR"' in launcher and
                "DESKTOP_SDK_LIBRARY=libdunlin-desktop.a" in launcher and
                '"$DUNLIN_CORE_BUILD_DIR/dunlin"' in launcher, "XCODE-MAKE-HANDOFF")
    mac.require(re.search(r"add_library\(\s*dunlin_kernel\s+STATIC\s+dunlin-compact/kernel/kernel\.c\s*\)",
                          cmake) and "target_compile_features(dunlin_kernel PUBLIC c_std_11)" in cmake and
                "dunlin-compact/kernel/*.c" in manifest, "CMAKE-MAKE-KERNEL")
    # CMake 的 macOS 核心目标只承诺内核和独立组件，不强行要求完整桌面构建。
    units, headers = sdk_inputs(root, sdk)
    mac.require(SDK_UNITS <= set(units) and len(units) == len(set(units)) and
                "include/dunlin/agent_sdk.h" in headers and "cp -R include/dunlin/compact " in sdk and
                '"$work/libdunlin.a" "$work/libdunlin-kernel.a"' in sdk and
                '"$core_build/libdunlin.a" "$core_build/libdunlin-kernel.a"' in core_build and
                not any(p.startswith(("desktop/", "dunlin-compact/", "dunlin-command/", "dunlin-copilot/"))
                        or p == "modules/tool_batch/scheduler.c" for p in units),
                "SDK-MAKE-HANDOFF", f"staged_units={len(units)} extra_headers={len(headers)}")
    patterns = re.findall(r"\$\(wildcard\s+([^()]+)\)", manifest)
    selected = expand(root, [token for row in patterns for token in row.split()
                             if token.startswith("dunlin-compact/") and token.endswith("*.c")])
    expected = expand(root, ["dunlin-compact/kernel/*.c", "dunlin-compact/plugins/**/*.c",
                             "dunlin-compact/runtime/*.c", "dunlin-compact/platform/*.c"])
    mac.require(sorted(expected) == sorted(selected), "MAKE-COMPACT", f"units={len(expected)}")
    match = re.search(r"^for source in (.+?);\s*do", core_build, re.M)
    if not match:
        raise ValueError("unrecognized macOS source list")
    skips = [token.strip() for branch in re.findall(r"^\s*([\w./*| -]+)\)\s*continue\s*;;", core_build, re.M)
             for token in branch.split("|")]
    desktop = {f for f in expand(root, shlex.split(match[1])) if not any(fnmatch.fnmatch(f, s) for s in skips)}
    make = {f for line in manifest.splitlines() if line.startswith(("DESKTOP =", "CLI_SOURCES ="))
            for f in re.findall(r"\bmodules/[\w./-]+\.c\b", line)}
    mac.require({"modules/tool_batch/scheduler.c", "modules/terminal_display/display.c"} <= make,
                "MAKE-COMPONENTS")
    mac.require(not desktop.intersection(make), "SINGLE-OBJECT-OWNER", " ".join(sorted(desktop & make)))


def mismatches(actual, expected):
    return sorted(name for name in expected if actual[name] != 1)


def archive_members(mac, path):
    return [n for n in mac.run([mac.cc.parent / "ar", "-t", path]).stdout.splitlines()
            if not n.startswith("__.SYMDEF")]


def artifacts(mac):
    files = {"kernel": mac.core / "libdunlin-kernel.a", "compact": mac.core / "libdunlin.a",
             "desktop": mac.core / "libdunlin-desktop.a", "command": mac.core / "dunlin",
             "display": mac.core / "modules/terminal_display/display.o", "test": mac.sdk}
    expected = {"kernel": KERNEL, "compact": COMPACT, "desktop": DESKTOP,
                "display": {"dc_terminal_display", "dc_terminal_display_n"},
                "command": KERNEL | COMPACT | DESKTOP, "test": KERNEL | COMPACT | DESKTOP}
    symbols = {}
    for tag, file in files.items():
        before = hashlib.sha256(file.read_bytes()).hexdigest()
        symbols[tag] = Counter(mac.symbols(file))
        bad = mismatches(symbols[tag], expected[tag])
        mac.require(not bad and hashlib.sha256(file.read_bytes()).hexdigest() == before,
                    "MACHO-" + tag, f"sha256={before} required={len(expected[tag])} bad={bad}")
    for left, right in (("kernel", "compact"), ("kernel", "desktop"),
                        ("compact", "desktop"), ("display", "desktop")):
        overlap = set(symbols[left]) & set(symbols[right])
        mac.require(not overlap, f"UNIQUE-{left}-{right}", " ".join(sorted(overlap)))
    # 验证已有静态内核的真实未定义符号，不能仅凭公共头推断依赖闭包。
    external = mac.run([mac.cc.parent / "nm", "-gu", files["kernel"]]).stdout
    imported = set(re.findall(r"^_(\w+)$", external, re.M))
    minimal = {"__stack_chk_fail", "__stack_chk_guard", "bzero", "strcmp", "strncmp", "strlen",
               "memmove", "memcpy", "memset", "memcmp", "__memcpy_chk", "__memset_chk"}
    mac.require(bool(imported) and not (imported - minimal), "KERNEL-IMPORTS", " ".join(sorted(imported)))
    mac.require(archive_members(mac, files["kernel"]) == ["kernel.o"], "KERNEL-ARCHIVE")
    manifest = text(mac.root, "Makefile").replace("\\\n", " ")
    group = re.search(r"\$\(addprefix\s+dunlin-compact/platform/macos/,([^)]+)\)", manifest)
    if not group:
        raise ValueError("unknown macOS platform source group")
    base = ["dunlin-compact/runtime/*.c", "dunlin-compact/plugins/**/*.c",
            "dunlin-compact/platform/*.c", "modules/tool_batch/scheduler.c"]
    base.extend("dunlin-compact/platform/macos/" + item for item in group[1].split())
    desired = Counter(Path(src).stem + ".o" for src in expand(mac.root, base))
    actual = Counter(archive_members(mac, files["compact"]))
    mac.require(actual == desired and max(actual.values()) == 1, "COMPACT-ARCHIVE",
                f"members={sum(actual.values())} missing={desired - actual} extra={actual - desired}")
    # 测试动态库与发布 SDK 的角色不同。记录其生产输入漂移，避免将旧产物当成工作树全量复验。
    source_manifest = mac.sdk.with_name("inputs.json")
    if source_manifest.is_file():
        data = json.loads(source_manifest.read_text())
        mac.require(data["artifact"]["sha256"] == hashlib.sha256(mac.sdk.read_bytes()).hexdigest(),
                    "TEST-ARTIFACT-PIN", data["at"])
        drift = []
        for row in data["inputs"]:
            path = (mac.root / row["path"]).resolve()
            path.relative_to(mac.root)
            if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != row["sha256"]:
                drift.append(row["path"])
        print("SOURCE-DRIFT", len(drift), "of", len(data["inputs"]), *drift)
        compact = [p for p in drift if p.startswith(("dunlin-compact/", "include/dunlin/compact/"))]
        mac.require(not compact, "TEST-COMPACT-SNAPSHOT", " ".join(compact))
    else:
        mac.require(False, "TEST-ARTIFACT-PIN", "missing inputs.json")
    collision(mac, files, symbols)


def collision(mac, files, symbols):
    # 普通链接对静态库按需取成员，可能隐藏重复。只在临时目录对已知冲突成员显式共链。
    for owner, member, duplicate, name in (
            ("compact", "scheduler.o", "modules_tool_batch_scheduler.co", "dl_tool_batch_run"),
            ("display", None, "modules_terminal_display_display.co", "dc_terminal_display")):
        if not (symbols[owner][name] and symbols["desktop"][name]):
            continue
        if member:
            mac.run([mac.cc.parent / "ar", "-x", files[owner], member])
        mac.run([mac.cc.parent / "ar", "-x", files["desktop"], duplicate])
        original = mac.work / member if member else files[owner]
        extra = mac.work / (owner + "-desktop.o")
        (mac.work / duplicate).rename(extra)
        source = "int main(void) { return 0; }\n"
        cmd = [mac.cc, "-isysroot", mac.env["SDKROOT"], "-x", "c", "-", "-x", "none",
               "-o", mac.work / ("compare-" + owner)]
        mac.run([*cmd, original], source)
        mac.run([*cmd, extra], source)
        both = mac.run([*cmd, original, extra], source, check=False)
        print("EXPLICIT-LINK", owner, "individual=0,0", "combined=" + str(both.returncode),
              both.stderr[:600].rstrip())
        mac.require(both.returncode == 0, "EXPLICIT-LINK-" + owner, name)


def bridge(mac):
    module = Path(MAC) / "Sources/CDesktop"
    stage = mac.work / "bridge"
    shutil.copytree(mac.root / "include/dunlin", stage / "include/dunlin")
    shutil.copytree(mac.root / module, stage / module)
    # 仅让 Clang 构造 Swift 正在导入的模块。不连接服务，不执行系统组查询。
    source = """@import CDesktop;
    __typeof__(&dc_open) store_open = dc_open;
    __typeof__(&dc_run_native_message_with_knowledge) start = dc_run_native_message_with_knowledge;
    __typeof__(&dc_owner_root_attach) attach = dc_owner_root_attach;
    __typeof__(&dc_owner_root_detach) detach = dc_owner_root_detach;
    __typeof__(&dc_owner_take_helper) take = dc_owner_take_helper;
    """
    for label, root in (("IN-TREE", mac.root), ("PUBLIC", stage)):
        args = [mac.cc, "-x", "objective-c", "-fsyntax-only", "-fmodules",
                "-fmodules-cache-path=" + str(mac.work / ("pcm-" + label)),
                "-isysroot", mac.env["SDKROOT"], "-I", root / module, "-I", root / "include",
                "-fmodule-map-file=" + str(root / module / "module.modulemap"), "-"]
        result = mac.run(args, source, check=False)
        if result.returncode:
            print(result.stderr[:1000].rstrip())
        mac.require(not result.returncode, "BRIDGE-" + label, f"exit={result.returncode}")


def owner(mac):
    # 使用公开头独立编译，不能通过引用内部 owner.h 补足漏出的声明。
    program = mac.work / "owner"
    domain = mac.work / "owner-store"
    domain.mkdir(mode=0o700)
    linked = mac.run([mac.cxx, *mac.flags, "-Wall", "-Wextra", "-Werror", "-pedantic",
                      "-std=c++11", Path(__file__).with_name("owner.cpp"), mac.sdk, "-o", program],
                     check=False)
    if linked.returncode:
        print(linked.stderr[:1000].rstrip())
    mac.require(linked.returncode == 0, "OWNER-PUBLIC-CXX", f"exit={linked.returncode}")
    if linked.returncode:
        return
    result = mac.run([program, domain], check=False)
    print(result.stdout.rstrip())
    if result.stderr:
        print(result.stderr[:1000].rstrip())
    mac.require(result.returncode == 0 and "PASS owner lifecycle" in result.stdout,
                "OWNER-LIFETIME", f"exit={result.returncode}")


def budget(mac):
    program = mac.work / "budget"
    mac.run([mac.cc, *mac.flags, "-O1", "-Wall", "-Wextra", "-std=c11", "-ffunction-sections",
             "-DDUNLIN_CLI_DESKTOP_SDK", "-iquote", mac.root / "dunlin-command/src",
             Path(__file__).with_name("budget.c"), mac.sdk, "-Wl,-dead_strip", "-o", program])
    result = mac.run([program], check=False)
    print(result.stdout.rstrip())
    if result.stderr:
        print(result.stderr[:500].rstrip())
    mac.require(not result.returncode and result.stdout.count("PASS ") == 5,
                "MODEL-BUDGET-WIRE", f"exit={result.returncode}")


def negative(mac):
    from public_abi import bad_linkage, declarations, references
    # 不改任何产品输入，独立喂入缺链接保护、私有头、间接依赖和重复符号。
    source = '/* #include <AppKit/AppKit.h> */\nconst char *hint="//";\n'
    mac.require(not platform_edges(source) and
                bool(platform_edges(source + '# import <Security/Security.h>\n')) and
                bool(platform_edges('#include <rclcpp/rclcpp.hpp>\n')) and
                bool(platform_edges('#include "dunlin/native_vault_macos.h"\n')),
                "FIXTURE-PLATFORM")
    fixture = 'module CDesktop { header "../../../../include/dunlin/desktop.h" }'
    hidden = fixture.replace("include/dunlin/desktop.h", "desktop/internal.h")
    mac.require(not private_exports(mac.root, fixture) and
                private_exports(mac.root, hidden) == ["desktop/internal.h"], "FIXTURE-MODULEMAP")
    mac.require(layer_edge("modules/tool_batch/scheduler.c", "desktop/internal.h") and
                layer_edge("dunlin-compact/kernel/kernel.c", "include/dunlin/compact/agent.h") and
                not layer_edge("dunlin-compact/kernel/kernel.c", "include/dunlin/compact/kernel.h"),
                "FIXTURE-DEPENDENCY")
    mac.require(mismatches(Counter(["ak_get", "ak_get"]), {"ak_get", "ak_create"}) ==
                ["ak_create", "ak_get"], "FIXTURE-MISSING-AND-DUPLICATE")
    declaration = "int dc_example(void);\n"
    ast = mac.run([mac.cc, *mac.flags, "-x", "c", "-std=c11", "-fsyntax-only", "-Xclang",
                   "-ast-dump", "-"], declaration).stdout
    names = declarations(ast)
    def probe(body):
        ir = mac.run([mac.cxx, *mac.flags, "-std=c++11", "-x", "c++", "-S", "-emit-llvm",
                      "-o", "-", "-"], body + references(names)).stdout
        return bad_linkage(names, ir)
    mac.require(names == {"dc_example"} and probe(declaration) == ["dc_example"] and
                not probe('extern "C" ' + declaration), "FIXTURE-CXX-LINKAGE")
