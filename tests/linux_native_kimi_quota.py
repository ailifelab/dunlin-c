"""Verify installed GTK Kimi usage in an offline container with a private keyring."""
import ctypes as C
import hashlib
import http.server
import json
import os
from pathlib import Path
import ssl
import sys
import threading
import time

from linux_native_usage import Atspi, P, S, Server, load_sdk, native, take


AUTHORITY = "api.kimi.com"
ENDPOINT = "https://" + AUTHORITY + "/coding/v1"
PROVIDER = "Owned Kimi Code"
ROUTE = "owned-kimi-quota"
SECRET = "owned-kimi-access-fixture"
GENERATION = "owned-generation-fixture"


class Peer(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        self.server.errors.append("unexpected POST, including OAuth refresh")
        self.send_error(405)

    def do_GET(self):
        if (self.path != "/coding/v1/usages" or self.headers.get("Host") != AUTHORITY
                or self.headers.get("Authorization") != "Bearer " + SECRET):
            self.server.errors.append("unexpected Kimi usage route or credential")
            self.send_error(401)
            return
        self.server.calls.append(self.path)
        payload = {
            "usages": {
                "limit_5h": {"used_ratio": "0.25" if len(self.server.calls) == 1 else "0.50"},
                "limit_7d": {"used_ratio": "1"},
                "limit_month_total": {"used_ratio": "0"},
                "limit_month_code": {"used_ratio": "1.25"},
            },
            "boosterWallet": {
                "balance": {"type": "BOOSTER", "amountLeft": 25000000},
                "monthlyChargeLimit": {"currency": "USD"},
            },
        }
        raw = json.dumps(payload).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


class Vault(C.Structure):
    _fields_ = [("service", S), ("directory", S), ("status", C.c_long)]


Load = C.CFUNCTYPE(C.c_int, P, S, C.POINTER(P))


class ModelVault(C.Structure):
    _fields_ = [("user", P), ("load", Load), ("save", P)]


class Bundle:
    def __init__(self, library, directory):
        self.driver = C.CDLL(library)
        self.driver.dc_linux_vault_save.argtypes = [C.POINTER(Vault), S, S]
        self.driver.dc_linux_vault_save.restype = C.c_int
        self.driver.dc_linux_vault_load.argtypes = [C.POINTER(Vault), S, C.POINTER(P)]
        self.driver.dc_linux_vault_load.restype = C.c_int
        canonical = os.fsencode(directory.resolve())
        self.vault = Vault(b"org.dunlin.Copilot.Provider", canonical, 0)
        self.key = b"plan-kimi-" + hashlib.sha256(canonical).hexdigest()[:28].encode()

    def set(self, expires, generation=GENERATION):
        raw = None if expires is None else json.dumps(dict(
            access_token=SECRET, refresh_token="owned-kimi-refresh-fixture",
            generation=generation, expires_at=expires, scope="",
            client_id="17e5f671-d194-4dfb-9706-5516cb48c098")).encode()
        assert self.driver.dc_linux_vault_save(C.byref(self.vault), self.key, raw), self.vault.status
        return raw

    def unchanged(self, sdk, expected):
        value = P()
        assert self.driver.dc_linux_vault_load(C.byref(self.vault), self.key, C.byref(value))
        try:
            assert (C.string_at(value) if value else None) == expected, "quota changed the vault bundle"
        finally:
            sdk.dc_free(value)

    def ready(self, sdk, reference):
        helper = self.driver.dc_linux_vault_load_optional_unlocked
        helper.argtypes = [C.POINTER(Vault), S, C.POINTER(P), P]
        helper.restype = C.c_int

        @Load
        def load(_, key, out):
            return helper(C.byref(self.vault), key, out, None)

        resolve = sdk.dc_account_model_credential_current
        resolve.argtypes = [S, S, S, C.POINTER(ModelVault), C.POINTER(C.c_int)]
        resolve.restype = P
        vault = ModelVault(None, load, None)
        error = C.c_int()
        result = resolve(self.vault.directory, b"kimi-account", reference.encode(), C.byref(vault), C.byref(error))
        try:
            return bool(result), error.value
        finally:
            sdk.dc_free(result)


def seed(sdk, data, reference):
    directory = os.fsencode(data)
    catalog = sdk.dc_identity_open(directory)
    assert catalog
    sdk.dc_identity_close(catalog)
    store = sdk.dc_open(directory)
    assert store
    try:
        providers = [
            dict(id=ROUTE, routeID=ROUTE, name=PROVIDER, endpoint=ENDPOINT,
                 protocolName="chat", authentication="kimi-account",
                 credentialID=reference, credentialRevision=1),
            dict(id="owned-custom", routeID="owned-custom", name="Owned route without quota",
                 endpoint="http://127.0.0.1:1/v1", protocolName="chat", authentication="none"),
        ]
        request = dict(op="config.save", revision=0, models=[], providers=providers)
        take(sdk, sdk.dc_workspace_request(store, json.dumps(request).encode()))
    finally:
        sdk.dc_close(store)


def open_quota(ui):
    ui.click("设置…")
    ui.click("服务商")
    ui.named(PROVIDER)
    ui.named("Owned route without quota")
    ui.wait("one supported quota action", lambda: ui.names().count("刷新额度") == 1)


def observed(ui, remaining):
    summary = ui.text("可用余额 USD 0.25000000", "5 小时剩余 " + remaining,
                      "7 天剩余 0.0%", "本月会员剩余 100.0%")
    assert "本月 Kimi Code" not in summary


def main():
    directory, sdk_path, application, vault_path, cert, key = sys.argv[1:7]
    data = Path(directory)
    data.mkdir(mode=0o700)
    sdk = load_sdk(sdk_path)
    bundle = Bundle(vault_path, data)
    reference = bundle.key.decode() + "-" + GENERATION[:16]
    seed(sdk, data, reference)
    Atspi.init()
    with Server(("127.0.0.1", 443), Peer) as peer:
        peer.errors, peer.calls = [], []
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        peer.socket = context.wrap_socket(peer.socket, server_side=True)
        threading.Thread(target=peer.serve_forever, daemon=True).start()
        try:
            with native(application, data, data.parent / "native-first.log", (peer,)) as ui:
                open_quota(ui)
                ui.named("额度暂不可用")
                assert not peer.calls
                initial = bundle.set(int(time.time()) + 3600)
                ui.click("刷新额度")
                observed(ui, "75.0%")
                assert len(peer.calls) == 1
                bundle.unchanged(sdk, initial)
                print("PASS GTK Kimi official HTTPS projection with valid private keyring bundle", flush=True)

            bundle.unchanged(sdk, initial)
            print("Installed resolver before cold open:", bundle.ready(sdk, reference), flush=True)
            with native(application, data, data.parent / "native-cold.log", (peer,)) as ui:
                open_quota(ui)
                response = ui.wait("cold quota result", lambda: next((name for name in ui.names()
                                   if "5 小时剩余" in name or name == "额度暂不可用"), None))
                automatic = response != "额度暂不可用"
                if not automatic:
                    print("Cold query unavailable; HTTPS count:", len(peer.calls),
                          "; installed resolver:", bundle.ready(sdk, reference), flush=True)
                    assert len(peer.calls) == 1
                    ui.click("刷新额度")
                observed(ui, "50.0%")
                assert len(peer.calls) == 2
                bundle.unchanged(sdk, initial)
                expired = bundle.set(int(time.time()) - 5)
                ui.click("刷新额度")
                ui.named("额度暂不可用")
                assert len(peer.calls) == 2
                bundle.unchanged(sdk, expired)
                print("PASS GTK Kimi cold quota refresh and expired-bundle suppression without renewal", flush=True)

            stale = bundle.set(int(time.time()) + 3600, "different-generation-fixture")
            with native(application, data, data.parent / "native-stale.log", (peer,)) as ui:
                open_quota(ui)
                ui.named("额度暂不可用")
                bundle.unchanged(sdk, stale)
                assert len(peer.calls) == 2
            removed = bundle.set(None)
            with native(application, data, data.parent / "native-removed.log", (peer,)) as ui:
                open_quota(ui)
                ui.named("额度暂不可用")
                assert len(peer.calls) == 2
                bundle.unchanged(sdk, removed)
            assert not peer.errors and peer.calls == ["/coding/v1/usages"] * 2
            print("PASS GTK Kimi stale and removed keyring bundles disallow quota and OAuth calls")
            assert automatic, "Automatic cold query failed although manual refresh recovered"
        finally:
            peer.shutdown()


if __name__ == "__main__":
    main()
