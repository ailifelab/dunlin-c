"""以私有重编服务提供审阅，随包命令提供终端。两端都不派发模型或工具。"""
import ctypes as C
import hashlib
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import permissions as checks

patch = Path(sys.argv[3]).resolve(strict=True)
assert patch.is_relative_to(checks.home)
sdk = C.CDLL(str(patch))
for name in ("dc_native_service_close", "dc_native_service_catalog", "dc_native_service_take",
             "dc_native_service_bind", "dc_native_service_finish"):
    old, local = getattr(checks.sdk, name), getattr(sdk, name)
    local.argtypes, local.restype = old.argtypes, old.restype
    assert C.cast(local, C.c_void_p).value != C.cast(old, C.c_void_p).value
checks.sdk = sdk
before = checks.identity()
checks.log("PRIVATE SERVICE", sys.argv, before, hashlib.sha256(patch.read_bytes()).hexdigest())
with checks.trace():
    for phase in ("deadline", "idle", "cancel", "lost", "early_no", "pair"):
        checks.grants.run_cases([lambda f: checks.terminal(f, phase)])
        checks.log("PASS", phase)
assert checks.identity() == before
