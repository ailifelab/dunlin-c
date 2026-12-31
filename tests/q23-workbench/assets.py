"""只读核对本轮真实应用的运行时和可供验收的发布者入口。"""
from hashlib import sha256
import json
import os
from pathlib import Path
import sys

here = Path(__file__).resolve().parent
assert sys.platform == "darwin" and Path(os.environ["HOME"]).is_relative_to(here/".scratch")
assets = Path(os.environ["DUNLIN_TEST_DSH_ASSETS"]).resolve(strict=True)
assert assets.parts[-3:] == ("Contents", "Resources", "ExtensionAssets")
manifest = (assets/"assets.json").read_bytes()
print("assets", assets, sha256(manifest).hexdigest())
expected = "85391d4838a8d861699fe5c55078d74d0f9feaafc6332c905ee9fb3cb368442b"
seen = set()
entries = []
for item in json.loads(manifest)["files"]:
    name = item["path"]
    path = (assets/name).resolve(strict=True)
    assert path.is_relative_to(assets) and name not in seen
    seen.add(name)
    digest = sha256(path.read_bytes()).hexdigest()
    assert digest == item["sha256"], name
    if name.endswith("web/runtime.js") or "dsh-catppuccin" in name:
        print(name, digest)
    if digest == expected:
        entries.append(name)
print("PASS manifest", len(seen), "verified")
print("dsh-catppuccin 0.2.6 pinned client", expected, "matches", entries)
if entries:
    print("需另行核对完整发行包、身份、版本、绑定和激活条件")
else:
    print("UNVERIFIED H05 随包清单中未发现指定客户端，不尝试发布或获取外部插件")
