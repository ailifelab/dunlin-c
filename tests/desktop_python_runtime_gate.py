"""Stock Bionic must reject the unsupported interpreter without persisting it."""
import ctypes
import json
import pathlib
import sys
import tempfile


assert sys.version_info[:2] == (3, 6)
library = ctypes.CDLL(sys.argv[1])
Pointer, String = ctypes.c_void_p, ctypes.c_char_p
for name, args, result in [
    ("dc_open", [String], Pointer), ("dc_close", [Pointer], None),
    ("dc_free", [Pointer], None), ("dc_extensions_call", [Pointer, String, Pointer], Pointer),
]:
    function = getattr(library, name)
    function.argtypes, function.restype = args, result


with tempfile.TemporaryDirectory(prefix="dunlin-unsupported-python-") as temporary:
    state = pathlib.Path(temporary) / "state"
    state.mkdir(mode=0o700)
    directory = str(state).encode()
    assets = pathlib.Path("candidate/usr/share/dunlin-copilot/ExtensionAssets").resolve()
    store = library.dc_open(directory)
    assert store and assets.is_dir()

    def request(operation, **fields):
        data = library.dc_extensions_call(store, json.dumps(dict(op=operation, **fields)).encode(), None)
        assert data
        try:
            return json.loads(ctypes.string_at(data))
        finally:
            library.dc_free(data)

    try:
        assert request("extensions.assets", path=str(assets))["ok"]
        assert request("python.configure", executable=sys.executable) == {
            "ok": False, "error": "python_version_unsupported"}
        before = request("python.status")
        assert before["ok"] and before["data"] == {"healthy": False, "executable": ""}
    finally:
        library.dc_close(store)
    store = library.dc_open(directory)
    assert store
    try:
        assert request("python.status") == before
    finally:
        library.dc_close(store)
print("PASS Bionic stock Python 3.6 refusal leaves no configured or running worker across reopen.")
