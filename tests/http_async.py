"""Exercise the standalone curl multi request against an owned HTTP peer."""
import ctypes as C
import http.server
import sys
import threading
import time

lib = C.CDLL(sys.argv[1])
callback = C.CFUNCTYPE(C.c_size_t, C.c_void_p, C.c_void_p, C.c_size_t)


class Config(C.Structure):
    _fields_ = [
        ("url", C.c_char_p), ("method", C.c_char_p), ("body", C.c_char_p),
        ("size", C.c_size_t), ("headers", C.c_void_p), ("timeout", C.c_uint),
        ("limit", C.c_size_t), ("callback", callback), ("user", C.c_void_p),
        ("hooks", C.c_void_p),
    ]


def bind(name, result, *args):
    f = getattr(lib, name)
    f.restype, f.argtypes = result, args
    return f


ptr = C.c_void_p
start = bind("http_async_start", ptr, C.POINTER(Config))
poll = bind("http_async_poll", C.c_int, ptr)
cancel = bind("http_async_cancel", None, ptr)
drop = bind("http_async_free", None, ptr)
body = bind("http_async_get_response", ptr, ptr)
status = bind("http_async_get_status_code", C.c_long, ptr)
init = bind("curl_global_init", C.c_int, C.c_long)
cleanup = bind("curl_global_cleanup", None)
free = C.CDLL(None).free
free.argtypes, free.restype = [ptr], None
held = threading.Event()
release = threading.Event()


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        assert self.rfile.read(int(self.headers["Content-Length"])) == b"request"
        if self.path == "/hold":
            held.set()
            release.wait(4)
            return
        self.send_response(200)
        self.end_headers()
        self.wfile.write(b"abc")
        self.wfile.flush()
        time.sleep(.05)
        try:
            self.wfile.write(b"def")
        except (BrokenPipeError, ConnectionResetError):
            pass


def drive(handle, until=lambda state: state >= 4):
    end = time.monotonic() + 3
    while time.monotonic() < end:
        state = poll(handle)
        if until(state):
            return state
        time.sleep(.002)
    raise AssertionError("transfer never reached expected state")


assert init(3) == 0
try:
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Peer) as peer:
        thread = threading.Thread(target=peer.serve_forever)
        thread.start()
        seen = bytearray()

        @callback
        def receive(_, data, size):
            seen.extend(C.string_at(data, size))
            return size

        def new(path, limit=16, timeout=1500):
            url = f"http://127.0.0.1:{peer.server_port}/{path}".encode()
            config = Config(url, b"POST", b"request", 7, None, timeout, limit,
                            receive, None, None)
            handle = start(C.byref(config))
            assert handle
            return handle, config

        try:
            for path, limit, timeout, expected in (
                    ("stream", 16, 1500, 4), ("stream", 4, 1500, 5),
                    ("hold", 16, 1500, 6), ("hold", 16, 150, 5)):
                held.clear()
                seen.clear()
                handle, borrowed = new(path, limit, timeout)
                try:
                    assert not body(handle)
                    if expected == 6:
                        assert drive(handle, lambda state: held.is_set()) < 4
                        cancel(handle)
                        cancel(handle)
                    assert drive(handle) == expected
                    if expected == 4:
                        assert status(handle) == 200 and seen == b"abcdef"
                        data = body(handle)
                        assert data
                        try:
                            assert C.string_at(data) == b"abcdef"
                        finally:
                            free(data)
                        assert not body(handle)
                        cancel(handle)
                        assert poll(handle) == 4
                    else:
                        assert not body(handle)
                finally:
                    drop(handle)
        finally:
            release.set()
            peer.shutdown()
            thread.join()
finally:
    cleanup()
print("PASS: POST streaming, bounded body, quiet cancellation, timeout and terminal ownership")
