"""复用真实身份与命令，只在临时目录检查老版本偏好恢复。"""
import ctypes as C
import json
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from cli_desktop_prefs import call, read, run, sdk, seed, show, write


def legacy(base):
    root = seed(base)
    file = root / "settings.json"
    for mode in ("agent", "full-access", "request"):
        raw = json.dumps(dict(general=dict(defaultPermissionMode=mode), untouched="PRIVATE_EXTRA")).encode()
        file.write_bytes(raw)
        assert read(root, "permissions.get", chat="second")["mode"] == mode
        print("mode", mode, "C default OK", flush=True)
        initial = show(root)
        assert initial["settings"]["default-permission"] == mode
        assert initial["settings"]["theme"] == "system" and initial["settings"]["show-reasoning"] is False
        assert file.read_bytes() == raw
        updated = write(root, initial, "theme", "light")
        assert updated == show(root)
        saved = json.loads(file.read_bytes())
        assert saved["theme"] == "light" and saved["profileID"] == "" and saved["showReasoning"] is False
        assert saved["untouched"] == "PRIVATE_EXTRA" and saved["general"]["defaultPermissionMode"] == mode
        assert read(root, "permissions.get", chat="second")["mode"] == mode
        print("PASS Command read / update / reopen", mode)
    for raw in [b"{}", b'{"general":{"defaultPermissionMode":"unknown"}}',
                b'{"profileID":null,"general":{"defaultPermissionMode":"agent"}}',
                b'{"showReasoning":1,"general":{"defaultPermissionMode":"full-access"}}',
                b'{"general":{"defaultPermissionMode":"full-access","defaultPermissionMode":"agent"}}',
                b'{"general":{"defaultPermissionMode":"request\\u0000agent"}}',
                b'{"general":{"defaultPermissionMode":"full-access"}}'+b' '*65536]:
        file.write_bytes(raw)
        call(root, "settings-show", code=1)
        assert read(root, "permissions.get", chat="second")["mode"] == "request"
        assert file.read_bytes() == raw
    file.write_bytes(b'{"general":{"defaultPermissionMode":"full-access"}}')
    os.link(file, base / "entry")
    assert read(root, "permissions.get", chat="second")["mode"] == "request"
    call(root, "settings-show", code=1)
    print("PASS malformed, ambiguous, oversized and linked files refused without overwrite")


run(legacy)
