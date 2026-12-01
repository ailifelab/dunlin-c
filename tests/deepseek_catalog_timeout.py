"""Real libcurl catalog timeout with a loopback CONNECT stall and fake vault."""
import ctypes as C
import json
import os
import socketserver
import sys
import tempfile
import threading


sdk = C.CDLL(sys.argv[1])
Pointer, String = C.c_void_p, C.c_char_p
Load = C.CFUNCTYPE(C.c_int, Pointer, String, C.POINTER(Pointer))
Save = C.CFUNCTYPE(C.c_int, Pointer, String, Pointer)


class Vault(C.Structure):
    _fields_ = [("user", Pointer), ("load", Load), ("save", Save)]


allocator = C.CDLL(None)
allocator.strdup.argtypes = [String]
allocator.strdup.restype = Pointer
effects = []


@Load
def load(_, ref, out):
    effects.append("load")
    out[0] = allocator.strdup(b"OWNED-FIXTURE-TOKEN")
    return int(bool(out[0]))


@Save
def save(_, ref, value):
    effects.append("save")
    return 0


for name, args, result in [
    ("dc_deepseek_account_open", [String, C.POINTER(Vault), Pointer], Pointer),
    ("dc_deepseek_account_request", [Pointer, String], Pointer),
    ("dc_deepseek_account_close", [Pointer], None),
    ("dc_free", [Pointer], None),
]:
    function = getattr(sdk, name)
    function.argtypes, function.restype = args, result

seen = []
release = threading.Event()


class Proxy(socketserver.StreamRequestHandler):
    def handle(self):
        seen.append(self.rfile.readline(512).split()[:2])
        release.wait(20)


proxy = socketserver.TCPServer(("127.0.0.1", 0), Proxy)
thread = threading.Thread(target=proxy.serve_forever, daemon=True)
thread.start()
os.environ["HTTPS_PROXY"] = "http://127.0.0.1:{}".format(proxy.server_address[1])
os.environ.pop("https_proxy", None)
os.environ["NO_PROXY"] = ""
os.environ.pop("no_proxy", None)
vault = Vault(None, load, save)
try:
    with tempfile.TemporaryDirectory(prefix="dunlin-catalog-stall-") as temporary:
        account = sdk.dc_deepseek_account_open(temporary.encode(), C.byref(vault), None)
        assert account
        try:
            reply = sdk.dc_deepseek_account_request(account, b'{"op":"models"}')
            assert reply
            try:
                result = json.loads(C.string_at(reply))
            finally:
                sdk.dc_free(reply)
        finally:
            sdk.dc_deepseek_account_close(account)
        assert result == dict(ok=False, error="account_models_timeout", httpStatus=0, transportCode=28), result
        assert seen == [[b"CONNECT", b"api.deepseek.com:443"]] and effects == ["load"]
        print("PASS catalog pre-HTTP CONNECT stall: transport 28, HTTP 0; one request and no vault writes.")
finally:
    release.set()
    proxy.shutdown()
    proxy.server_close()
    thread.join(3)
