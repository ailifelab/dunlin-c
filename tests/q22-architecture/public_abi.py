"""逐头检查 C11 与 C++11。用调用方的真实符号名检查链接，单靠语法通过不够。"""
import re
from collections import defaultdict


def declarations(ast):
    names = set()
    for line in ast.splitlines():
        if "FunctionDecl " not in line and not ("-VarDecl " in line and line.endswith(" extern")):
            continue
        if " static" in line:
            continue
        match = re.search(r"\b((?:dunlin|ah|ak|dc|dl)_\w+) '", line)
        if match:
            names.add(match.group(1))
    return names


def references(names):
    return "".join(f"decltype(&{f}) volatile q22_{f} = &{f};\n" for f in sorted(names))


def bad_linkage(names, ir):
    # 不用 extern "C" 包裹被测头。直接检查本机编译器绑定到的声明。
    bound = dict(re.findall(r"^@q22_(\w+) = [^\n@]*@([^\s,]+)", ir, re.M))
    return sorted(f for f in names if bound.get(f) != f)


def check(mac):
    root = mac.root / "include"
    headers = sorted(h.relative_to(root) for h in (root / "dunlin").rglob("*.h")
                     if not h.name.endswith("_linux.h") and h.name != "esp32.h")
    exports = set(mac.symbols(mac.sdk))
    c_flags = [mac.cc, *mac.flags, "-std=c11", "-x", "c"]
    cpp_flags = [mac.cxx, *mac.flags, "-std=c++11", "-x", "c++"]
    warnings = ["-Wall", "-Wextra", "-Werror", "-pedantic"]
    errors, mangled, observed = [], defaultdict(list), set()
    probes = {}
    for h in headers:
        source = f"#include <{h}>\n"
        c = mac.run([*c_flags, *warnings, "-Xclang", "-ast-dump", "-fsyntax-only", "-"],
                    source, check=False)
        names = declarations(c.stdout) if not c.returncode else set()
        cpp = mac.run([*cpp_flags, *warnings, "-S", "-emit-llvm", "-o", "-", "-"],
                      source + references(names), check=False)
        for lang, result in (("C11", c), ("C++11", cpp)):
            if result.returncode:
                errors.append((h, lang))
                print("HEADER", h, lang, result.stderr[:620].strip())
        if c.returncode or cpp.returncode:
            continue
        observed.update(names)
        for symbol in bad_linkage(names, cpp.stdout):
            mangled[symbol].append(str(h))
        # 每个头独立编译，避免先行声明掩盖遗漏的链接保护。只链接库实际承诺的交集。
        if names & exports:
            probes[h] = names & exports
    mac.require(not errors, "STANDALONE-HEADERS", f"headers={len(headers)} errors={len(errors)}")
    mac.require({"ak_create", "ah_agent_run", "dunlin_open_with_transports", "dc_free",
                 "dc_run_native_message_with_knowledge", "dc_sha256", "dc_prepare_text_spans",
                 "dl_terminal_pool_close"} <= observed & exports, "ABI-COVERAGE",
                f"declared={len(observed)} desktop_exports={len(observed & exports)}")
    for symbol, headers_for_symbol in sorted(mangled.items()):
        print("CXX-LINKAGE", symbol, ",".join(headers_for_symbol))
    mac.require(not mangled, "CXX-LINKAGE", f"wrong_symbols={len(mangled)}")
    print("NOT-IN-DESKTOP-SDK", " ".join(sorted(observed - exports)))
    # 公共头中的小型插件或独立目标可能不由桌面测试库提供，不把符号缺席猜成 ABI 失配。
    # 修复遗漏的链接保护后也必须覆盖原来的符号，不能根据尚存的错误缩小链接范围。
    basis = ("dunlin/compact/runtime.h", "dunlin/desktop.h", "dunlin/terminal.h",
             "dunlin/content_hash.h", "dunlin/context_prep.h")
    chosen = sorted(probes)
    names = set().union(*(probes[h] for h in chosen))
    source = "".join(f"#include <{h}>\n" for h in chosen)
    mac.require(set(basis) <= {str(h) for h in chosen} and names == observed & exports and bool(names),
                "ABI-LINK-INPUT", f"symbols={len(names)}")
    for lang, flags in (("C11", c_flags), ("C++11", cpp_flags)):
        body = references(names)
        if lang == "C11":
            body = body.replace("decltype(", "__typeof__(")
        out = mac.work / ("abi-" + lang)
        result = mac.run([*flags, *warnings, "-", "-x", "none", mac.sdk, "-o", out],
                         source + body + "int main(void){return 0;}\n", check=False)
        if result.returncode:
            print("LINK", lang, result.stderr[:4000].rstrip())
        else:
            mac.run([out])
        mac.require(result.returncode == 0, "EXTERNAL-" + lang, f"exit={result.returncode}")
