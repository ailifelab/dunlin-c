"""只追加逐件校验的本地复验包。读取时不解包、不运行任何归档程序。"""
import hashlib
import io
import json
from pathlib import Path
import re
import sys
import tarfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from routing import BASE, REPORT, check, digest

ROOT = REPORT / "inputs"
PACK = ROOT / "audit.tar.xz"
INDEX = ROOT / "audit.json"


def inventory():
    manifest = json.loads(INDEX.read_text())
    check(PACK.resolve() == PACK and INDEX.resolve() == INDEX and
          digest(PACK.read_bytes()) == manifest["archive_sha256"], "复验包摘要不符")
    return manifest


def verify_archive(contents=None):
    manifest = inventory()
    seen = {}
    with tarfile.open(PACK, "r|xz") as package:
        for item in package:
            key = item.name
            check(item.isfile() and key not in seen and key in manifest["files"] and
                  not Path(key).is_absolute() and ".." not in Path(key).parts, "异常归档条目 " + key)
            with package.extractfile(item) as stream:
                hasher = hashlib.sha256()
                keep = contents is not None and Path(key).suffix in (".swift", ".c", ".inc", ".h", ".m", ".md")
                data = bytearray()
                for chunk in iter(lambda: stream.read(262144), b""):
                    hasher.update(chunk)
                    if keep:
                        data.extend(chunk)
            if keep:
                contents[BASE / key] = bytes(data)
            seen[key] = hasher.hexdigest()
    check(seen == manifest["files"], "复验包缺失、错位或内容变化")
    return manifest


def seal(build):
    check(re.fullmatch(r"raw[0-9]+", build) and ROOT.resolve() == ROOT and not PACK.exists() and
          not INDEX.exists(), "需要独立的首次归档目录")
    from check import collect
    doc = collect(build + "-a", build)
    check(not doc["evidence"]["sources_changed"], "请使用相同的构建输入")
    expected = dict(doc["source_sha256"])
    current = json.loads((ROOT / build / "build.json").read_text())
    for path, sha in current["inputs"].items():
        check(expected.setdefault(path, sha) == sha, "编译输入与审计使用不同版本 " + path)
    for log in sorted((REPORT / "runs").glob("*.json")):
        for spec in json.loads(log.read_text())["inputs"][:2]:
            check(expected.setdefault(spec["path"], spec["sha256"]) == spec["sha256"], "同一路径有不同二进制")
    for log in sorted((REPORT / "routes").glob("*.json")):
        spec = json.loads(log.read_text())
        check(expected.setdefault(spec["binary"], spec["binary_sha256"]) == spec["binary_sha256"], "分派二进制不匹配")
    for source in sorted(ROOT.glob("raw*/build.json")):
        for name, wanted in json.loads(source.read_text())["outputs"].items():
            if name.endswith("build.log"):
                check(digest(source.with_name("build.log").read_bytes()) == wanted, "编译日志不匹配")
            else:
                check(expected.get(name) == wanted, "构建与实测产物不符")
    # 留存每次测试的二进制，以及本次用于构建、定位的输入。临时模块缓存和无关任务不入包。
    # 先固定会被其他开发者继续编辑的文本和编译输入，任何不一致都必须在创建归档前中止。
    stable = {}
    for name, sha in expected.items():
        f = BASE / name
        check(not Path(name).is_absolute() and ".." not in Path(name).parts and BASE in f.resolve().parents and
              f.is_file() and digest(f.read_bytes()) == sha, "待归档的来源已变化 " + name)
        if not name.startswith(".tmp/"):
            stable[name] = f.read_bytes()
    with PACK.open("xb") as out, tarfile.open(fileobj=out, mode="w:xz", preset=7) as archive:
        for path, sha in sorted(expected.items()):
            f = BASE / path
            check(not Path(path).is_absolute() and ".." not in Path(path).parts and BASE in f.resolve().parents and
                  f.is_file(), "文件不在仓库或含链接 " + path)
            data = stable[path] if path in stable else f.read_bytes()
            check(digest(data) == sha, "非对应版本 " + path)
            header = tarfile.TarInfo(path)
            header.size = len(data)
            header.mode = 0o600
            archive.addfile(header, io.BytesIO(data))
    with INDEX.open("x") as stream:
        json.dump(dict(build=build, files=expected, archive_sha256=digest(PACK.read_bytes())),
                  stream, indent=2, sort_keys=True)
        stream.write("\n")


if __name__ == "__main__":
    if len(sys.argv) > 1:
        check(len(sys.argv) == 3 and sys.argv[1] == "--seal", "只允许 --seal rawN")
        seal(sys.argv[2])
    result = verify_archive()
    print("复验包逐件一致", result["build"], len(result["files"]), result["archive_sha256"])
