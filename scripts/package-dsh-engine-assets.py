#!/usr/bin/env python3
"""Encode a prepared ExtensionAssets tree for a signed engine catalog."""

import argparse
import hashlib
import json
import stat
import struct
from pathlib import Path, PurePosixPath


def pack(root, target):
    root = root.resolve(strict=True)
    data = json.loads((root / "assets.json").read_bytes())
    files = data["files"]
    if data["protocol"] != "dunlin.dsh.assets" or not 10 < len(files) <= 16384:
        raise ValueError("unsupported asset manifest")
    archive_hash = hashlib.sha256()
    seen = {"assets.json"}
    for row in files:
        name = row["path"]
        path = root / name
        if (PurePosixPath(name).as_posix() != name or not name
                or name.startswith("/") or "\\" in name or ".." in PurePosixPath(name).parts
                or len(name.encode()) > 512 or name in seen
                or path.resolve(strict=True) != path or not path.is_file()
                or path.stat().st_size > 64 * 1024 * 1024):
            raise ValueError("invalid asset member: " + name)
        row.pop("executable", None)
        if path.stat().st_mode & stat.S_IXUSR:
            row["executable"] = True
        seen.add(name)
    manifest = (json.dumps(data, separators=(",", ":")) + "\n").encode()
    if len(manifest) > 4 * 1024 * 1024:
        raise ValueError("engine manifest exceeds 4 MiB")
    with target.open("xb") as out:
        try:
            def write(raw):
                if out.tell() + len(raw) > 128 * 1024 * 1024:
                    raise ValueError("engine archive exceeds 128 MiB")
                out.write(raw)
                archive_hash.update(raw)

            def record(raw):
                write(struct.pack(">I", len(raw)))
                write(raw)

            write(b"DUNEAS1\n")
            record(manifest)
            for row in files:
                name = row["path"]
                raw = (root / name).read_bytes()
                if hashlib.sha256(raw).hexdigest() != row["sha256"]:
                    raise ValueError("asset digest mismatch: " + name)
                record(raw)
        except BaseException:
            out.close()
            target.unlink()
            raise
    return {"format": "dunlin.engine-files.v1", "digest": archive_hash.hexdigest(),
            "manifestDigest": hashlib.sha256(manifest).hexdigest()}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("assets", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    print(json.dumps(pack(args.assets, args.output)))
