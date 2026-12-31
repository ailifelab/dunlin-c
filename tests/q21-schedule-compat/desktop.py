"""复用原专测的真实 Command 和桌面服务入口；不配置模型或启动投递。"""
import fcntl
from pathlib import Path
import subprocess
import sys

if not __debug__:
    raise RuntimeError("必须开启断言")
sys.path.insert(0, str(Path("tests").resolve()))
from cli_desktop_schedules import change, create, detail, run, setup, store, sdk

work = Path(sys.argv[3]).resolve()
assert work.parent == Path(".tmp/q21-compat").resolve()
root = work / "data" / "desktop"
tool = str(work / "bin" / "schedule-compat")
db = str(root / "conversations.sqlite")
setup(root, ["chat"])
row = create(root, "chat", "every", 60)
paused = run(root, *change("pause", "chat", row))["schedule"]
before = detail(root, "chat", paused)
assert paused == dict(row, state="paused", revision=2)
for op in ("prepare-downgrade", "restore-upgrade"):
    cmd = [tool, op, "--all-identities", db]
    for name in ("identities.lock", "desktop.lock"):
        with (root / name).open("rb") as lease:
            fcntl.flock(lease, fcntl.LOCK_EX | fcntl.LOCK_NB)
            result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=10)
            assert result.returncode == 1 and not result.stdout and result.stderr.startswith(b"lease:")
    subprocess.run(cmd, check=True, timeout=10)
    if op == "prepare-downgrade":
        for lang in ("c", "cpp"):
            subprocess.run([str(work / "bin" / ("fixed-" + lang + "-peer")), "desktop", db,
                            paused["id"], str(paused["targetMs"])], check=True, timeout=10)
with store(root) as handle:
    assert sdk.get(handle, "schedule.get", chat="chat", id=paused["id"]) == dict(before, chat="chat")
    assert not sdk.take(sdk.lib.dc_messages(handle, b"chat"))
assert detail(root, "chat", paused) == before
assert run(root, "schedule-paused", "chat")["schedules"] == [paused]
assert not run(root, "schedule-due", "chat")["schedules"]
assert not run(root, "schedule-history", "chat")["receipts"]
edited = run(root, *change("edit", "chat", paused, "Edited"))["schedule"]
assert edited == dict(paused, revision=3)
print("PASS CLI pause -> .1 C/C++ -> SDK and CLI exact readback, both leases, edit remains paused, no input")
