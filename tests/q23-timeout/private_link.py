"""按主线 sdk5 同批清单编译全部桌面 C 文件。仅在本组私有目录生成测试库。"""
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import zipfile

from original import OUT, ROOT, candidate, environment, hashes, now, output, save


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def link(name):
    meta_path = OUT / "sdk5-source.json"
    snapshot = OUT / "fix4-source"
    packed = snapshot / "source.zip"
    spec = json.loads((snapshot / "inputs.json").read_bytes())
    assert digest(meta_path) == spec["sdk5"] == "8ae4bf80d36a3fa7db33462f9fef41e354b66d0f72d3efe2b35b6d326d931ad3"
    assert digest(packed) == spec["source"]
    spec5 = json.loads(meta_path.read_bytes())
    original = {row["path"]: row["sha256"] for row in spec5["inputs"]}
    expected = spec["inputs"]
    changed = "modules/agent_presentation/presentation.c"
    assert original.keys() == expected.keys() and [k for k in expected if expected[k] != original[k]] == [changed]
    before = OUT / "archive-mac3" / changed
    assert digest(before) == original[changed]
    replacement = before.read_bytes().replace(b"&&!o->denied&&!o->not_executed)", b"&&!o->denied)")
    assert hashlib.sha256(replacement).hexdigest() == expected[changed]
    assert digest(ROOT / changed) == expected[changed]
    # 只借用 sdk5 自身的内核、运行时和固定版本第三方库。桌面结构及所有相关编译单元来自同一份快照。
    native = {k: v for k, v in expected.items() if k.startswith("build/")}
    assert set(spec["archives"]) == {"build/q23-e/libdunlin.a", "build/q23-e/libdunlin-kernel.a"}
    native.update(spec["archives"])
    assert hashes([ROOT / p for p in native]) == native
    assert all(Path(arg).relative_to(ROOT).as_posix() in native for arg in spec5["command"] if arg.endswith(".a"))
    # sdk5 清单未列出四个 macOS 私有头。逐项对照构建前、后的源码指纹，保持相同包含路径。
    extra = json.loads((snapshot / "additional.json").read_bytes())
    mac = [OUT / name for name in ("mac3-before.json", "mac3-after.json")]
    assert len(extra) == 4 and not (extra.keys() & expected.keys())
    for path in mac:
        master = json.loads(path.read_bytes())
        assert all(master[k] == v for k,v in extra.items())
    watched = [*candidate("sdk5"), meta_path, packed, snapshot / "inputs.json", Path(__file__).resolve(),
               *mac, snapshot / "additional.json", *(snapshot / "additional" / k for k in extra),
               ROOT / changed, *(ROOT / p for p in native)]
    pinned = hashes(watched)
    dest = output(name + "-link")
    library = dest / "libdunlin-test.dylib"
    commands = []
    start = now()
    with tempfile.TemporaryDirectory(dir=OUT / ".work") as tmp, (dest / "build.log").open("x") as log:
        cwd = Path(tmp)
        env = environment(cwd)
        with zipfile.ZipFile(packed) as bundle:
            assert set(bundle.namelist()) == set(expected) - set(native)
            for filename in bundle.namelist():
                target = cwd / filename
                assert target.resolve().is_relative_to(cwd.resolve())
                target.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
                with target.open("xb") as f:
                    f.write(bundle.read(filename))
                assert digest(target) == expected[filename]
        for k,v in extra.items():
            assert k.startswith("dunlin-compact/platform/macos/") and k.endswith(".h")
            assert (cwd / k).resolve().is_relative_to(cwd.resolve())
            with (cwd / k).open("xb") as f:
                f.write((snapshot / "additional" / k).read_bytes())
            assert digest(cwd / k) == v
        proj = spec5["project_files_command"]
        cmd = spec5["command"]
        assert proj[-2] == cmd[-2] == "-o" and cmd.count(proj[-1]) == 1
        assert cmd[-1] == str(ROOT / spec5["artifact"]["path"])
        assert all(p in expected for p in cmd if p.endswith(".c"))
        local = str(cwd / "project_files.o")
        for args in (["/usr/bin/clang", "--version"],
                     ["/usr/bin/clang", *proj[1:-1], local],
                     ["/usr/bin/clang", *(local if p == proj[-1] else p for p in cmd[1:-1]), str(library)]):
            print(shlex.join(args), file=log, flush=True)
            commands.append(args)
            subprocess.run(args, cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
        assert hashes(watched) == pinned
        save(dest / "manifest.json", dict(inputs=pinned, start=start, end=now(), commands=commands,
             changed=changed, objects=hashes([Path(local)]), library=hashes([library]), stable=True))
    with (OUT / (name + ".ready")).open("x") as marker:
        print(digest(library), "", library.relative_to(ROOT), file=marker)
    print(name, digest(library))


if __name__ == "__main__":
    if sys.platform != "darwin" or not __debug__ or len(sys.argv) != 2:
        raise SystemExit("需要 macOS、启用断言和唯一私有批名。")
    link(sys.argv[1])
