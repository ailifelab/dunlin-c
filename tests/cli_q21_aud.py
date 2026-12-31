"""三个本地目录的独立首读、持锁读及来源文件回归。参数为 CLI 和桌面测试共享库。"""
import argparse
from contextlib import contextmanager
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
LISTS = ("plugin-catalog", "plugin-community-list", "skill-catalog")
DEFAULTS = [dict(id=k, entries=[], updatedAt=0) for k in ("dunlin-common", "dshseek")]


def require(condition, detail):
    if not condition:
        raise AssertionError(detail)


def snapshot(root):
    # SQLite 的读者锁暂存在共享内存。其余文件连同 WAL、目录和链接逐个核查。
    def item(f):
        if f.is_symlink():
            return ("link", os.readlink(str(f)))
        if f.is_dir():
            return ("dir",)
        st = f.stat()
        return (st.st_ino, st.st_mtime_ns, hashlib.sha256(f.read_bytes()).hexdigest())
    return {str(f.relative_to(root)): item(f) for f in root.rglob("*")
            if not f.name.endswith("-shm")}


def open_library(path):
    lib = C.CDLL(str(path))
    p, s = C.c_void_p, C.c_char_p
    for name, args, ret in (
            ("dc_identity_snapshot", [s], p), ("dc_read_view", [s, s], p),
            ("dc_identity_open", [s], p), ("dc_identity_close", [p], None),
            ("dc_open", [s], p), ("dc_close", [p], None), ("dc_free", [p], None),
            ("dc_bind_identity", [p, s], C.c_int), ("dc_catalog_call", [p, s, p], p)):
        fn = getattr(lib, name)
        fn.argtypes, fn.restype = args, ret
    return lib


@contextmanager
def writer(lib, root):
    root.mkdir(mode=0o700)
    catalog = lib.dc_identity_open(os.fsencode(root))
    require(catalog, "身份目录初始化失败")
    try:
        store = lib.dc_open(os.fsencode(root))
        require(store, "写者初始化失败")
        try:
            require(lib.dc_bind_identity(store, b"local"), "身份绑定失败")
            yield store
        finally:
            lib.dc_close(store)
    finally:
        lib.dc_identity_close(catalog)
    # Linux 上先用 SDK 的基础只读接口单独核验 SQLite 空日志文件。
    # 此处不访问任何目录服务，下面的目录首读仍要求文件逐字节、时间和节点号不变。
    if sys.platform == "linux":
        before = snapshot(root)
        for raw in (lib.dc_identity_snapshot(os.fsencode(root)),
                    lib.dc_read_view(os.fsencode(root), b'{"op":"config.list"}')):
            require(raw, "基础数据库不可读")
            lib.dc_free(raw)
        after = snapshot(root)
        for path in ("identities.sqlite-wal", "conversations.sqlite-wal"):
            if path in after and path not in before:
                require(after[path][-1] == hashlib.sha256(b"").hexdigest(), "日志出现新记录")
                before[path] = after[path]
        require(after == before, "基础查询修改了持久数据")


def run(cli, root, *args, **kwargs):
    user = kwargs.get("identity", "local")
    code = kwargs.get("code", 0)
    before = snapshot(root)
    proc = subprocess.run([str(cli), "--json", "--desktop-data", str(root), "--identity", user, *args],
                          input=b"", stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=15)
    after = snapshot(root)
    changed = sorted(k for k in set(before) | set(after) if before.get(k) != after.get(k))
    require(not changed, (args[0], "持久文件发生变化", changed))
    require(proc.returncode == code, (args[0], user, "实际退出码", proc.returncode, "期望", code))
    require(not proc.stderr and proc.stdout.count(b"\n") == 1, (args[0], "输出通道错误"))
    data = json.loads(proc.stdout)
    visible = json.dumps(data, ensure_ascii=False)
    require(not any(k in visible for k in ("PRIVATE_", "example.invalid", "publicKey", str(root), "https:")),
            (args[0], "未脱敏的目录输出"))
    if code:
        require(data.get("status") == "error" and isinstance(data.get("text"), str), (args[0], "缺错误回执"))
        return data["text"]
    require(set(data) == {"identity", "sources"} and data["identity"] == user, (args[0], "身份或结构异常"))
    return data["sources"]


def first_read(cli, lib, base):
    for command in LISTS:
        expected = DEFAULTS if command == "plugin-community-list" else []
        for busy in (True, False):
            root = base / (command + ("-busy" if busy else "-idle"))
            with writer(lib, root):
                require(not list(root.glob("*sources.json")), "夹具意外创建配置")
                if busy:
                    require(run(cli, root, command) == expected, (command, "持锁首读失败"))
                    require(run(cli, root, command) == expected, (command, "持锁重读失败"))
                    run(cli, root, command, identity="other", code=69)
            require(run(cli, root, command) == expected, (command, "无写者读取失败"))
            require(run(cli, root, command) == expected, (command, "无写者重读失败"))
            run(cli, root, command, identity="other", code=69)
            require(not list(root.glob("*sources.json")), "首次读取发布了配置")
        print("PASS", command, "双租约、释放后和独立新目录首读一致，无持久变化，错身份 69")


def populated(cli, lib, base):
    from desktop_catalog_bundle_fixture import create_archive, create_artifact, encode, signed, signer, sha
    root = base / "populated"
    config = root / "catalog-sources.json"
    community = root / "plugin-index-sources.json"
    url = "https://example.invalid"
    with writer(lib, root) as db:
        def publish(op, **params):
            raw = lib.dc_catalog_call(db, encode(dict(op=op, id="owned", **params)), None)
            require(raw, (op, "夹具未收到回执"))
            try:
                result = json.loads(C.string_at(raw))
            finally:
                lib.dc_free(raw)
            require(result.get("ok") is True, (op, result.get("error")))
            return result["data"]

        # 真实服务只接收测试签名和数据，绝不下载、安装或运行包。
        publish("catalog.add", title="PRIVATE_source", url=url+"/catalog", publicKey=signer.public)
        for cmd in ("plugin-catalog", "skill-catalog"):
            row, = run(cli, root, cmd)
            require(row["revision"] == -1 and row["entries"] == [], (cmd, "未验证来源错误"))
        theme = dict(protocol="dunlin.extension", major=1, packageId="owned-theme", version="1.0.0",
                     kind="theme", displayName="PRIVATE_LABEL", engines=dict(dunlin="desktop@1", host="native-theme"),
                     platforms=["macos", "linux"], architectures=["arm64", "x86_64"], capabilities=[],
                     requires=[], dependencies=[], theme=dict(scheme="dark", tokens=dict(accent="#7755ff")))
        plugin, skin = create_archive(url, theme, {"dunlin.json": encode(theme)})
        skill, book = create_artifact(url, "owned-book")
        signed_rows = publish("catalog.verify", envelope=signed(1, [plugin, skill]))
        require(len(signed_rows) == 1, "签名来源缺失")
        publish("catalog.community.add", title="PRIVATE_index", url=url+"/index")
        index = dict(format=1, plugins=[dict(name="owned-example", title="PRIVATE_title",
                     repository=dict(url=url+"/source"), install="PRIVATE_command")])
        publish("catalog.community.import", index=encode(index).decode())
        visible = {cmd:run(cli, root, cmd) for cmd in LISTS}
        for cmd, package, archive in (("plugin-catalog", "owned-theme", skin), ("skill-catalog", "owned-book", book)):
            row, = visible[cmd]
            entry, = row["entries"]
            version, = entry["versions"]
            require(row["id"] == "owned" and row["enabled"] is True and row["revision"] == 1, (cmd, "来源错误"))
            require(entry["packageId"] == package and version["digest"] == sha(archive), (cmd, "串包或摘要错误"))
            require(version["installable"] is True and version["installed"] is False,
                    (cmd, "可安装性与原生服务不一致", version.get("reason")))
        listed = visible["plugin-community-list"]
        require(listed[:2] == DEFAULTS and len(listed) == 3 and listed[2]["entries"] == ["owned-example"]
                and listed[2]["updatedAt"] > 0, "社区索引缓存不一致")
        for cmd in LISTS:
            run(cli, root, cmd, identity="other", code=69)
        guards(cli, root)
        file_cases(cli, root, config, community, encode, visible)
    for cmd in LISTS:
        require(run(cli, root, cmd) == visible[cmd], (cmd, "释放后结果不一致"))
    print("PASS 签名主题、技能、社区缓存与来源文件一致，禁用、冲突、损坏和管理命令守卫通过")


def guards(cli, root):
    run(cli, root, "plugin-catalog", "python", "/missing/assets", "/missing/python3", code=64)
    run(cli, root, "plugin-source-refresh", "owned", code=64)
    run(cli, root, "plugin-community-sync", "owned", code=64)
    run(cli, root, "skill-plan", "owned", "owned-book", "1.0.0", code=69)


def file_cases(cli, root, config, community, encode, visible):
    original = config.read_bytes()
    saved = json.loads(original)
    first, = saved["sources"]
    try:
        for change in ([dict(first, enabled=False)], []):
            config.write_bytes(encode(dict(saved, sources=change)))
            for cmd in ("plugin-catalog", "skill-catalog"):
                row, = run(cli, root, cmd)
                require(row["enabled"] is False and row["entries"][0]["versions"][0]["installable"] is False,
                        (cmd, "漏掉停用状态"))
        extra = dict(first, id="new", url="https://example.invalid/new", title="A_PRIVATE_new")
        config.write_bytes(encode(dict(saved, sources=[first, extra])))
        for cmd in ("plugin-catalog", "skill-catalog"):
            new, owned = run(cli, root, cmd)
            require(new["id"] == "new" and new["revision"] == -1 and new["entries"] == [] and
                    owned == visible[cmd][0], (cmd, "新增来源排序或签名缓存错误"))
        for edited in (dict(first, publicKey="0"*64), dict(first, url=extra["url"]), dict(first, id="other")):
            config.write_bytes(encode(dict(saved, sources=[edited])))
            for cmd in ("plugin-catalog", "skill-catalog"):
                run(cli, root, cmd, code=1)
        config.unlink()
        for cmd in ("plugin-catalog", "skill-catalog"):
            require(run(cli, root, cmd) == visible[cmd], (cmd, "无配置的历史库读取错误"))
    finally:
        config.write_bytes(original)
    for path, commands in ((config, ("plugin-catalog", "skill-catalog")), (community, ("plugin-community-list",))):
        raw = path.read_bytes()
        backup = root / (path.name + ".backup")
        path.rename(backup)
        try:
            for invalid in (b"{", b"{}", b"x"*262145):
                path.write_bytes(invalid)
                for cmd in commands:
                    run(cli, root, cmd, code=1)
            path.unlink()
            path.symlink_to(backup)
            for cmd in commands:
                run(cli, root, cmd, code=1)
        finally:
            if path.is_symlink() or path.exists():
                path.unlink()
            backup.rename(path)
        require(path.read_bytes() == raw, "没有恢复测试夹具")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    parser.add_argument("sdk", type=Path)
    opt = parser.parse_args()
    cli, library = opt.cli.resolve(strict=True), opt.sdk.resolve(strict=True)
    old = Path.cwd()
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="q21-aud-") as tmp:
        base = Path(tmp).resolve()
        os.environ.clear()
        os.environ.update(PATH="/usr/bin:/bin:/usr/local/bin", TZ="UTC", LANG="C")
        for key in ("HOME", "TMPDIR", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME",
                    "XDG_STATE_HOME", "XDG_RUNTIME_DIR"):
            folder = base / key
            folder.mkdir(mode=0o700)
            os.environ[key] = str(folder)
        os.environ["CFFIXED_USER_HOME"] = os.environ["HOME"]
        os.chdir(base)
        try:
            lib = open_library(library)
            first_read(cli, lib, base)
            populated(cli, lib, base)
        finally:
            os.chdir(old)


if __name__ == "__main__":
    main()
