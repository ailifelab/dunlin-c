"""在第三次响应尚未完成时到达任务时限，要求保留原始阶段断言。"""
import ctypes as C
from pathlib import Path
import sys
import tempfile
import time
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import desktop_context_summary_timeout as fixture

def main(path):
    assert __debug__
    sdk = fixture.SDK(path)
    p, s = C.c_void_p, C.c_char_p
    for name, args in (("dc_run_with_secret", [p,s,s,s,p,s]), ("dc_read_trajectory", [s,s])):
        fn = getattr(sdk.lib, name)
        fn.argtypes, fn.restype = args, p
    original = fixture.TimeoutPeer.response
    def delayed(self, *args):
        result = original(self, *args)
        if len(self.server.requests) == 3:
            time.sleep(2)
        return result
    with tempfile.TemporaryDirectory() as tmp, patch.object(fixture.TimeoutPeer, "response", delayed):
        try:
            fixture.run(sdk, Path(tmp), "task", False)
        except AssertionError as exc:
            assert exc.args == (["read"] * 3,), exc
            print("PASS interrupted response retained all three observed requests")
        else:
            raise AssertionError("预期原时限断言拒绝未完成的读取序列")

if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(strict=True))
