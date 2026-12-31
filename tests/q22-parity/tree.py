"""按主线程接手哈希固定与 macOS 入口有关的文本，不复制构建产物。"""
import gzip
import json
from pathlib import Path
import sys
import tarfile
sys.path.insert(0, str(Path(__file__).resolve().parent))
from base import (FIRST, ROOT, OUT, APP, CMD, OLD, check, digest, read, relative, sha, source, owned, save)

INITIAL = ROOT / "reports/q22/lead/initial.json"
FX = OUT / "fx12"
INPUT = FX / "code.json.gz"
PREFIXES = ("desktop/", "modules/", "dunlin-command/src/", "dunlin-copilot/macos/Sources/", "include/dunlin/")
EXT = {".h", ".inc", ".c", ".m", ".swift", ".modulemap"}


def relevant(name):
    return (name.startswith(PREFIXES) and Path(name).suffix in EXT and
            not any(word in name.lower() for word in ("linux", "windows", "esp32", "/tests/")))


def capture():
    # 并行编辑不得污染基线。只接受原先清单中有相同路径且逐字节摘要一致的文本。
    inputs = {n: v for n, v in read(INITIAL).items() if relevant(n)}
    result, missed, origins = {}, {}, {}
    for name, expected in inputs.items():
        for path, origin in [(ROOT / name, "tree"), (INITIAL.parent / "sources" / expected, "lead")]:
            if path.is_file() and not path.is_symlink():
                data = path.read_bytes()
                if digest(data) == expected:
                    result[name] = data.decode()
                    origins[name] = origin
                    break
        else:
            missed[name] = expected
    if missed:
        from artifacts import PACK, inventory
        former = inventory()["files"]
        with tarfile.open(PACK, "r|xz") as archive:
            for item in archive:
                name = item.name
                if name in missed and item.isfile() and former.get(name) == missed[name]:
                    data = archive.extractfile(item).read()
                    check(digest(data) == missed.pop(name), "历史输入损坏")
                    result[name] = data.decode()
                    origins[name] = "q21"
                    if not missed:
                        break
    if missed:
        pack = ROOT / "reports/q21/parity/inputs/delta6/changed.tar.xz"
        index = read(pack.with_name("changed.json"))
        check(sha(pack) == index["sha256"], "Q21 差异包摘要已变")
        with tarfile.open(pack, "r|xz") as archive:
            for item in archive:
                name = item.name
                if name in missed and item.isfile() and index["additional"].get(name) == missed[name]:
                    data = archive.extractfile(item).read()
                    check(digest(data) == missed.pop(name), "历史差异输入损坏")
                    result[name] = data.decode()
                    origins[name] = "delta6"
    if missed:
        import subprocess
        for name, expected in list(missed.items()):
            proc = subprocess.run(["git", "show", "a4f3caa:" + name], cwd=ROOT, capture_output=True)
            if not proc.returncode and digest(proc.stdout) == expected:
                result[name] = proc.stdout.decode()
                origins[name] = "a4f3caa"
                del missed[name]
    check(not missed, "不能恢复原始字节 " + str(list(missed)))
    print(len(inputs), "读取前期快照", [n for n,v in origins.items() if v!="tree"])
    owned(FX)
    data = json.dumps(result, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()
    with INPUT.open("xb") as stream:
        stream.write(gzip.compress(data, compresslevel=5, mtime=0))
    save(FX / "files.json", dict(sha256=sha(INPUT), initial=sha(INITIAL), files=inputs, origins=origins))


def load(live=False):
    if live:
        names = [p for d in PREFIXES for p in (ROOT / d).rglob("*") if relevant(relative(p)) and p.is_file()]
        check(not any(f.is_symlink() for f in names), "源文件含链接")
        return {p: p.read_bytes() for p in sorted(names)}
    index = read(FX / "files.json")
    check(sha(INPUT) == index["sha256"] and sha(INITIAL) == index["initial"], "基线摘要变化")
    data = json.loads(gzip.decompress(INPUT.read_bytes()))
    found = {k: digest(v.encode()) for k,v in data.items()}
    check(found == index["files"] == {k:v for k,v in read(INITIAL).items() if relevant(k)}, "基线内容不一致")
    return {ROOT / n: data[n].encode() for n in sorted(data)}


def select(files):
    source.PINNED.clear()
    source.PINNED.update(files)
    source.source.cache_clear()
    source.Locator.locate.cache_clear()


if __name__ == "__main__":
    if sys.argv[1:] == ["--capture"]:
        capture()
    frozen = load()
    now = load(True)
    changed = sorted(relative(f) for f in frozen.keys() | now.keys() if frozen.get(f) != now.get(f))
    print("接手", len(frozen), "现场", len(now), "变化", len(changed), changed[:15])
