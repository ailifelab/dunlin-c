"""普通模型入口不能跳过官方套餐目录确认。固定示例没有可用密钥。"""
from pathlib import Path
import os
import tempfile
from cli_desktop_batch import ready, snapshot, writes, invoke, IDENTITY

kinds = {
    "chatgpt": ("https://api.openai.com/v1", "responses"),
    "kimi": ("https://api.kimi.com/coding/v1", "chat"),
    "deepseek": ("https://api.deepseek.com/anthropic", "anthropic"),
}


def stage(request, saved):
    providers = list(saved["providers"])
    for kind, (url, protocol) in kinds.items():
        providers.append(dict(id="plan-" + kind, name="示例", endpoint=url, protocolName=protocol,
                              authentication=kind + "-account", credentialID="ref-" + kind,
                              credentialRevision=7))
    return request("config.save", revision=saved["revision"], models=saved["models"], providers=providers)


if __name__ == "__main__":
    os.environ["DUNLIN_TEST_SQL_PROCESS"] = "1"
    with tempfile.TemporaryDirectory(prefix="dl-roster-") as tmp:
        with ready(Path(tmp).resolve(), stage) as (root, db, config):
            before = snapshot(root, db)
            for name in kinds:
                for op in ("model-add", "model-add-batch"):
                    out = invoke(root, *IDENTITY, "--revision", str(config["revision"]), "--json",
                                 op, "plan-" + name, "misdirect", "not-in-list", "未确认", "512", code=1)
                    assert out["status"] == "error"
                    assert writes(db) == [] and snapshot(root, db) == before
                print("PASS", name, "official model catalog required, no partial change or side effects")
