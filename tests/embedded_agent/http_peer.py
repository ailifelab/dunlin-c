"""Real TLS refusal, ephemeral test key, no trust changes or external endpoints."""
import os
import socket
import ssl
import subprocess
import sys
import tempfile
import threading


def serve(listener, context, attempts):
    for _ in range(2):
        peer, _ = listener.accept()
        with peer:
            peer.settimeout(5)
            try:
                with context.wrap_socket(peer, server_side=True):
                    raise AssertionError("untrusted TLS handshake succeeded")
            except ssl.SSLError:
                attempts.append("refused")


ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
with tempfile.TemporaryDirectory() as root:
    key = os.path.join(root, "key.pem")
    cert = os.path.join(root, "cert.pem")
    subprocess.check_call(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                           "-days", "1", "-subj", "/CN=localhost", "-keyout", key,
                           "-out", cert], stderr=subprocess.DEVNULL)
    ctx.load_cert_chain(cert, key)

attempts = []
with socket.socket() as sock:
    sock.settimeout(8)
    sock.bind(("127.0.0.1", 0))
    sock.listen(3)
    thread = threading.Thread(target=serve, args=(sock, ctx, attempts), daemon=True)
    thread.start()
    endpoint = "https://127.0.0.1:{}".format(sock.getsockname()[1])
    env = dict(os.environ, NO_PROXY="127.0.0.1", no_proxy="127.0.0.1")
    subprocess.check_call([sys.argv[1], endpoint], timeout=9, env=env)
    thread.join(9)
    assert not thread.is_alive() and attempts == ["refused", "refused"], attempts
    sock.setblocking(False)
    try:
        unexpected, _ = sock.accept()
    except BlockingIOError:
        pass
    else:
        unexpected.close()
        raise AssertionError("unexpected reconnection")
