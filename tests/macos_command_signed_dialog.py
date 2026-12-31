"""复用已有 Xcode Debug 签名入口。退出 2 表示原产物通过，尚不能证明当前源码。"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import runpy
import subprocess
import sys
import tempfile

from macos_command_recheck import BUILD, CASES, ROOT, digest


def check(*args):
    try:
        return subprocess.check_output(args, cwd=ROOT, text=True, stderr=subprocess.STDOUT)
    except subprocess.CalledProcessError as error:
        # 保留信任检查的原始诊断。受限环境中的失败不能作为关闭签名检查的理由。
        print(error.output.rstrip(), file=sys.stderr)
        raise


def signed_inputs(app, core):
    contents = app / "Contents"
    launcher = contents / "MacOS/dunlin"
    command = contents / "Helpers/Dunlin Command.app/Contents/MacOS/dunlin"
    project = contents / "Helpers/Dunlin Project Command.app/Contents/MacOS/dunlin-project-command"
    supervisor = project.with_name("dunlin-project-command-supervisor")
    teams, hashes = set(), {}
    for target, identifier in (
        (app, "org.dunlin.desktop"), (launcher, "org.dunlin.desktop.command"),
        (command, "org.dunlin.command"), (project, "org.dunlin.desktop.project-command"),
        (supervisor, "org.dunlin.desktop.project-command-supervisor"),
    ):
        assert target == target.resolve(strict=True)
        check("codesign", "--verify", "--deep", "--strict", target)
        info = check("codesign", "-dvvv", target)
        assert "Authority=Apple Development" in info and "(runtime)" in info
        assert "Identifier=" + identifier in info.splitlines()
        teams.add(re.search(r"(?m)^TeamIdentifier=([A-Z0-9]{10})$", info)[1])
        ent = check("codesign", "-d", "--entitlements", "-", target)
        enabled = re.findall(r"\[Key\] ([\w.-]+)\s+\[Value\]\s+\[Bool\] true", ent)
        assert ("com.apple.security.app-sandbox" in enabled) == (target == project)
        if target == project:
            assert "com.apple.security.files.user-selected.read-write" in enabled
        hashes[identifier] = re.search(r"(?m)^CDHash=([a-f0-9]+)$", info)[1]
    assert len(teams) == 1
    # 启动器会换到嵌套的 Command，须核对真正执行的 Mach-O 与本次取库的构建目录。
    uuids = re.findall(r"UUID: ([0-9A-F-]+) \(arm64\)", check("xcrun", "dwarfdump", "--uuid", command, core / "dunlin"))
    assert len(uuids) == 2 and uuids[0] == uuids[1]
    hashes["uuid"] = uuids[0]
    for path in (launcher, command, project, supervisor, core / "dunlin", *core.glob("libdunlin*.a")):
        hashes[path.name if path.parent == core else str(path.relative_to(contents))] = digest(path)
    return hashes


def source_review(core):
    # 从链接映射找到实际对象，再核对编译器记录的文件。MD5 仅用于读取 DWARF 的版本信息。
    linked = dict((name, int(stamp, 16)) for stamp, name in re.findall(
        r"(?m)^(\w+) .* OSO (.+)$", check("nm", "-ap", core / "dunlin")))
    sources, stale = {}, []
    objects = {Path(p): p for p in linked if Path(p).parent == core / "dunlin-command/src"}
    for name in ("modules/terminal_display/display.o", "modules/desktop_language/macos.o"):
        objects[core / name] = str(core / name)
    for name in ("desktop", "agents", "workspace_commands", "project_files"):
        obj = core / "objects-v51" / ("desktop_" + name + ".co")
        objects[obj] = f"{core}/libdunlin-desktop.a({obj.name})"
    for name in ("platform/macos/workspace_local_bundle.o", "plugins/agent/loop.o"):
        obj = core / "dunlin-compact" / name
        objects[obj] = f"{core}/libdunlin.a({obj.name})"
    for obj, reference in objects.items():
        if not obj.is_file() or linked.get(reference) != int(obj.stat().st_mtime):
            stale.append(str(obj.relative_to(core)))
            continue
        if reference.endswith(")"):
            archive, member = reference[:-1].rsplit("(", 1)
            if subprocess.check_output(["ar", "-p", archive, member]) != obj.read_bytes():
                stale.append(str(obj.relative_to(core)))
                continue
        lines = check("xcrun", "dwarfdump", "--debug-line", obj)
        dirs = dict(re.findall(r'include_directories\[\s*(\d+)\] = "([^"]+)"', lines))
        for name, idx, checksum in re.findall(
                r'name: "([^"]+)"\s+dir_index: (\d+)\s+md5_checksum: (\w+)', lines):
            path = (ROOT / dirs[idx] / name).resolve()
            if not path.is_relative_to(ROOT) or path.suffix not in (".inc", ".c", ".m", ".h"):
                continue
            if path.is_relative_to(BUILD):
                if path.name != "dunlin_languages.inc":
                    continue
                generate = runpy.run_path(str(ROOT / "scripts/compile-macos-languages.py"))["build"]
                data = generate(ROOT / "catalogs/languages")
                key = path.name
            else:
                key = str(path.relative_to(ROOT))
                data = path.read_bytes() if path.is_file() else None
            current = hashlib.md5(data).hexdigest() if data is not None else None
            sources[key] = {"compiled": checksum, "current": current}
            if checksum != current:
                stale.append(key)
    expected = {"dunlin-command/src/desktop_dialog.inc", "dunlin-command/src/desktop_providers.c",
                "dunlin-command/src/desktop_owner.c", "dunlin-command/src/desktop_owner_macos.m",
                "dunlin-compact/platform/macos/workspace_local_bundle.c", "dunlin-compact/plugins/agent/loop.c",
                "desktop/agent_effect.inc", "desktop/workspace_commands.c", "desktop/project_files.c",
                "modules/terminal_display/display.c", "modules/desktop_language/macos.c", "dunlin_languages.inc"}
    return {"sources": sources, "unmatched": sorted(set(stale) | (expected - sources.keys()))}


def fixture(core, scratch):
    # 只链接原用例建档和查证使用的接口。不能默认拿其他轮次的 SDK 读写这一批数据。
    controls = (ROOT / "tests/cli_desktop_controls.py").read_text()
    table = controls.split("for name, args, result in (", 1)[1].split("):", 1)[0]
    names = re.findall(r'\("(dc_\w+)"', table)
    assert {"dc_workspace_request", "dc_open", "dc_identity_open", "dc_close"} <= set(names)
    exports, lib = scratch / "exports", scratch / "dialog.dylib"
    exports.write_text("".join(f"_{name}\n" for name in names))
    native = BUILD / "native-deps/macos26/lib"
    frameworks = "Foundation SystemConfiguration Security CoreFoundation CoreServices ImageIO CoreGraphics"
    check("xcrun", "clang", "-mmacosx-version-min=26.0", "-dynamiclib", "-Wl,-dead_strip",
          "-Xlinker", "-exported_symbols_list", "-Xlinker", exports, *(f"-Wl,-u,_{name}" for name in names),
          core / "libdunlin-desktop.a", core / "libdunlin.a", core / "libdunlin-kernel.a",
          native / "libjson-c.a", BUILD / "native-deps/media-current/lib/libcurl.a",
          native / "libssl.a", native / "libcrypto.a",
          *(arg for name in frameworks.split() for arg in ("-framework", name)),
          "-ledit", "-lsqlite3", "-lxml2", "-liconv", "-lz", "-lm", "-o", lib)
    assert not re.search(r"SecItem|SecKeychain|LAContext", check("nm", "-gu", lib))
    assert {line.split()[-1] for line in check("nm", "-gU", lib).splitlines()} == {"_" + s for s in names}
    return lib


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    if not __debug__ or sys.platform != "darwin" or platform.machine() != "arm64":
        parser.error("需要启用断言的 macOS arm64 主机")
    os.umask(0o077)
    app, output = args.app.resolve(strict=True), args.output.resolve()
    project, core = BUILD / "macos-acceptance", BUILD / "desktop/xcode-Debug"
    assert app.name == "Dunlin Copilot.app" and app.parent.name == "Debug"
    assert (project / ".dunlin-acceptance").read_text().strip() == "DunlinCopilot-Acceptance-v1"
    assert (project / "isolated").resolve() == project / "isolated" and core.resolve() == core
    assert not output.is_relative_to(app) and not output.is_relative_to(core)
    output.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(dir=project / "isolated", prefix="signed-") as directory:
        work = Path(directory)
        home = work / "home"
        home.mkdir()
        os.environ.clear()
        os.environ.update(PATH="/usr/bin:/bin:/usr/sbin:/sbin", HOME=str(home), CFFIXED_USER_HOME=str(home),
                          XDG_CONFIG_HOME=str(home), XDG_DATA_HOME=str(home), TMPDIR=directory,
                          LANG="en_US.UTF-8", LC_ALL="en_US.UTF-8", DUNLIN_LANGUAGE="en", NO_COLOR="1",
                          TERM="dumb", NO_PROXY="127.0.0.1,localhost", PYTHONDONTWRITEBYTECODE="1")
        before = signed_inputs(app, core)
        version = source_review(core)
        lib = fixture(core, work)
        (output / "inputs.json").write_text(json.dumps(dict(signed=before, fixture=digest(lib), **version), indent=2))
        cases = {label: (entry, marker) for label, entry, _, marker in CASES["core"]}
        for label in ("dialog", "permissions"):
            entry, marker = cases[label]
            with (output / (label + ".log")).open("xb") as log:
                subprocess.run([sys.executable, "-Bu", ROOT / f"tests/{entry}.py", app / "Contents/MacOS/dunlin", lib],
                               cwd=ROOT, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, check=True)
            result = (output / (label + ".log")).read_text()
            assert marker in result and "Traceback (" not in result
            if label == "dialog":
                assert "PASS temporary owner" in result
            print(result, end="")
        assert signed_inputs(app, core) == before and source_review(core) == version
    assert not work.exists()
    current = "unverified" if version["unmatched"] else "pass"
    (output / "status.json").write_text(json.dumps({"installed": "pass", "current": current}, indent=2))
    print("installed=pass current=" + current, "unmatched=" + str(len(version["unmatched"])))
    if version["unmatched"]:
        print("签名产物和当前源码的版本差异见", output / "inputs.json")
    return 2 if version["unmatched"] else 0


if __name__ == "__main__":
    sys.exit(main())
