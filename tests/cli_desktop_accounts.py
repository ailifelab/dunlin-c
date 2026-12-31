"""真实命令只测公开视图和拒绝路径。另给 --fixture PATH 才测合成登录和账号写入。"""
import contextlib
import ctypes as C
import datetime
import errno
import json
import os
from pathlib import Path
import pty
import select
import signal
import subprocess
import sys
import tempfile
import termios
import time

assert __debug__ and (len(sys.argv) == 3 or (len(sys.argv) == 5 and sys.argv[3] == "--fixture"))
cli, library = [str(Path(p).resolve(strict=True)) for p in sys.argv[1:3]]
fixture = str(Path(sys.argv[4]).resolve(strict=True)) if len(sys.argv) == 5 else None
os.umask(0o077)
sdk = C.CDLL(library)
P, S = C.c_void_p, C.c_char_p
for name, args, result in (
    ("dc_identity_open", [S], P), ("dc_identity_close", [P], None), ("dc_identity_request", [P, S], P),
    ("dc_open", [S], P), ("dc_close", [P], None), ("dc_workspace_request", [P, S], P),
    ("dc_read_view", [S, S], P), ("dc_free", [P], None),
    ("dc_confirm_model_deployment", [P, S, C.c_int64, S], P), ("dc_add_chat", [P, S, S, S], C.c_int),
):
    fn = getattr(sdk, name)
    fn.argtypes, fn.restype = args, result

kinds = ("chatgpt", "kimi", "deepseek")
catalog_ids = dict(chatgpt="gpt-catalog", kimi="k3.1-pro", deepseek="deepseek-flash")
endpoints = dict(chatgpt="https://api.openai.com/v1", kimi="https://api.kimi.com/coding/v1",
                 deepseek="https://api.deepseek.com/anthropic")
protocols = dict(chatgpt="responses", kimi="chat", deepseek="anthropic")
commands = ("status", "available", "login", "cancel", "logout", "models", "connect", "add-batch")
mac = sys.platform == "darwin"
forbidden = (b"fixture-private-", b"fixture-client", b"FIXTURE-USER", b"credentialID", b"credentialRevision",
             b"browserURL", b"user_code", b"userCode", b"access_token", b"refresh_token", b"device_code",
             b"auth.openai.com", b"www.kimi.com", b"platform.deepseek.com", b"127.0.0.1", b"keyEnvironment",
             b"systemPrompt", b"PRIVATE_REF", b"PRIVATE_KEY", b"SECRET_PROMPT", b"plan-chatgpt-", b"plan-kimi-",
             b"deepseek-account-", b"private-route", b"private-profile", b"private-model", b"private-provider")
controls = """import os,sys,fcntl,termios
os.setsid()
fcntl.ioctl(0,termios.TIOCSCTTY,0)
os.execv(sys.argv[1],sys.argv[1:])"""


def safe(blob):
    assert not any(key in blob for key in forbidden), "private value in output"
    assert b"runtime error:" not in blob and b"Sanitizer" not in blob


def encode(v):
    return json.dumps(v, ensure_ascii=False).encode()


def data(raw):
    assert raw
    try:
        result = json.loads(C.string_at(raw))
        assert result["ok"], result.get("error")
        return result.get("data")
    finally:
        sdk.dc_free(raw)


def public(raw, code):
    safe(raw)
    assert len(raw.splitlines()) == 1
    reply = json.loads(raw)
    assert isinstance(reply, dict)
    if code:
        assert reply.get("status") == "error" and reply.get("text")
    return reply


class Terminal:
    def __init__(self, test, command, env):
        self.master, self.slave = pty.openpty()
        self.before = termios.tcgetattr(self.slave)
        self.screen = b""
        self.p = subprocess.Popen([sys.executable, "-IBc", controls, *command], stdin=self.slave,
                                  stdout=subprocess.PIPE, stderr=self.slave, cwd=str(test.base), env=env)
        self.name = command[-2]

    def __enter__(self):
        return self

    def __exit__(self, *_):
        if self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(1)
            except subprocess.TimeoutExpired:
                self.p.kill()
                self.p.wait(5)
        os.close(self.master)
        os.close(self.slave)

    def wait(self, fragment):
        until = time.monotonic() + 8
        while fragment not in self.screen:
            assert time.monotonic() < until, ("timeout", self.name)
            if select.select([self.master], [], [], .1)[0]:
                self.screen += os.read(self.master, 4096)
                safe(self.screen)
            elif self.p.poll() is not None:
                raw = self.p.stdout.read()
                safe(raw)
                raise AssertionError(("no prompt", self.name, self.p.returncode, len(self.screen), raw[:180]))
        return self

    def write(self, line):
        os.write(self.master, line.encode() + b"\n")
        return self

    def answer(self, line):
        return self.wait(b"or Enter to decline: ").write(line)

    def result(self, expected=0):
        # macOS 会话组长关闭控制终端时会等待显示缓冲区排空，必须并行读两路。
        until = time.monotonic() + 12
        raw = b""
        while self.p.poll() is None or select.select([self.master], [], [], 0)[0]:
            assert time.monotonic() < until, ("completion timeout", self.name, len(self.screen), len(raw))
            ready = select.select([self.master, self.p.stdout], [], [], .08)[0]
            if self.p.stdout in ready:
                raw += os.read(self.p.stdout.fileno(), 65536)
            if self.master not in ready:
                continue
            try:
                chunk = os.read(self.master, 4096)
            except OSError as e:
                if e.errno == errno.EIO:
                    break
                raise
            if not chunk:
                break
            self.screen += chunk
        raw += self.p.communicate(timeout=3)[0]
        safe(self.screen + raw)
        assert self.p.returncode == expected, (self.name, "exit", self.p.returncode, raw[:180], len(self.screen))
        assert termios.tcgetattr(self.master) == self.before
        return public(raw, expected)


class Case:
    def __init__(self, base):
        self.base = base.resolve()
        self.root = self.base / "profiles"
        self.root.mkdir(mode=0o700)
        self.log = self.base / "events"
        self.log.touch(mode=0o600)
        path = str(self.base)
        self.env = dict(os.environ, HOME=path, CFFIXED_USER_HOME=path, TMPDIR=path,
                        XDG_CONFIG_HOME=path, XDG_CACHE_HOME=path, XDG_DATA_HOME=path,
                        Q21_ACCOUNTS_ROOT=path, Q21_ACCOUNTS_FAULT="")
        self.env.pop("Q21_ACCOUNTS_PROBE", None)
        self.base_args = ["--desktop-data", str(self.root), "--json", "--identity", "local"]
        assert self.plain("identity-init")["identity"] == "local"

    def plain(self, *args, **options):
        code = options.get("code", 0)
        use_fake = options.get("synthetic", False)
        name = fixture if use_fake else cli
        flags = options.get("flags", self.base_args)
        p = subprocess.run([name, *flags, *args], cwd=str(self.base), input=b"",
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=8,
                           env=dict(self.env, Q21_ACCOUNTS_FAULT=options.get("fault", "")))
        safe(p.stdout + p.stderr)
        assert p.returncode == code, (args[0], "exit", p.returncode)
        assert not p.stderr, args[0]
        return public(p.stdout, code)

    def registry(self):
        return data(sdk.dc_read_view(os.fsencode(self.root), encode(dict(op="config.list"))))

    @contextlib.contextmanager
    def owned(self):
        catalog = sdk.dc_identity_open(os.fsencode(self.root))
        assert catalog
        store = sdk.dc_open(os.fsencode(self.root))
        try:
            assert store
            yield catalog, store
        finally:
            sdk.dc_close(store)
            sdk.dc_identity_close(catalog)

    def save(self, registry):
        with self.owned() as (_, store):
            req = {k: registry[k] for k in ("revision", "models", "providers")}
            return data(sdk.dc_workspace_request(store, encode(dict(op="config.save", **req))))

    def events(self):
        return self.log.read_text()

    def seed(self, kind, letter="A"):
        (self.base / (kind + ".generation")).write_text(letter * (1 if kind == "deepseek" else 43))

    def available(self, kind, code=0, fault=""):
        i = len(self.events())
        answer = self.plain("account-available", kind, code=code, fault=fault, synthetic=True)
        assert set(self.events()[i:]) <= {"r"}, "availability caused an effect"
        return answer

    def tty(self, action, kind, *args, **options):
        assert fixture
        flags = self.base_args[:]
        if action in ("connect", "add-batch"):
            rev = options.get("revision", self.registry()["revision"])
            flags += ["--revision", str(rev)]
        return Terminal(self, [fixture, *flags, "account-" + action, kind, *args],
                        dict(self.env, Q21_ACCOUNTS_FAULT=options.get("fault", "")))

    def perform(self, action, kind, *args, **options):
        i = len(self.events())
        with self.tty(action, kind, *args, **options) as term:
            default = {"models": "refresh", "add-batch": "add"}.get(action, action)
            answer = options.get("answer", default)
            if answer is not None:
                term.answer(answer)
            result = term.result(options.get("code", 0))
        log = self.events()[i:]
        if "effects" in options:
            assert log.replace("r", "") == options["effects"], (kind, action, log)
        return result

    def scopes(self):
        h = subprocess.run([cli, "help"], cwd=str(self.base), env=self.env, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=8, check=True)
        for action in commands:
            assert ("account-" + action).encode() in h.stderr + h.stdout
        assert (b"account-migrate deepseek" in h.stderr + h.stdout) == mac
        for kind in kinds:
            self.plain("account-migrate", kind, code=64)
        self.plain("account-status", "kimi", flags=self.base_args[:3], code=64)
        self.plain("account-status", "kimi", flags=self.base_args[:-1] + ["not-current"], code=69)
        for action in commands:
            name = "account-" + action
            self.plain(name, code=64)
            self.plain(name, "invalid", code=64)
            self.plain(name, "kimi", "PRIVATE_REF", code=64)
            self.plain("--stdin", name, "kimi", code=64)
            self.plain("--revision", "0", name, "kimi", code=64)
            if action not in ("available", "status"):
                self.plain(name, "kimi", code=64)
        self.plain("account-raw", "kimi", code=64)
        self.plain("--revision", "0", "account-add-batch", "kimi", "m", "k3", "display", "512", code=64)
        for invalid in (["--config", "x"], ["--permissions", "agent"], ["--approval-default", "yes"]):
            self.plain(*invalid, "account-status", "kimi", code=64)
        print("PASS public command registration, mandatory identity, eight narrow parsers and noninteractive refusals")
        origin = self.registry()
        other = dict(id="kimi-account", endpoint="http://127.0.0.1:9/private-route", protocolName="chat",
                     name="private-provider", authentication="bearer", credentialID="PRIVATE_REF",
                     credentialRevision=7, keyEnvironment="PRIVATE_KEY")
        saved = self.save(dict(origin, providers=[other]))
        with self.owned():
            for kind in kinds:
                status = self.plain("account-status", kind)
                assert status == dict(identity="local", account=kind, providerID=kind + "-account",
                                      revision=1, configured=False, conflict=kind == "kimi", linkedModels=0)
                self.plain("account-available", kind, code=69)
        if fixture:
            self.perform("connect", "kimi", code=1, answer=None, effects="")
        assert self.registry() == saved
        other.update(id="taken", routeID="kimi-account")
        saved = self.save(dict(saved, providers=[other]))
        assert self.plain("account-status", "kimi")["conflict"]
        if fixture:
            self.perform("connect", "kimi", code=1, answer=None, effects="")
        assert self.registry() == saved
        print("PASS real CLI and SDK, live owner read, private route hidden, name collision and locked vault access denied")

    def lifecycle(self, kind):
        provider, model = kind + "-account", catalog_ids[kind]
        state = self.available(kind)
        assert not state["signedIn"] and not state["available"] and not state["connected"]
        for action in ("connect", "models", "logout", "cancel"):
            self.perform(action, kind, answer=None, code=1, effects="")
        self.perform("login", kind, answer="yes", code=1, effects="")
        self.perform("login", kind, answer="", code=1, effects="")
        expected = dict(kimi="ibes", chatgpt="mbmejks", deepseek="ibmes")
        result = self.perform("login", kind, effects=expected[kind])
        assert result["loginCompleted"] and result["available"] and not result["connected"]
        assert self.registry()["revision"] == 0 and self.available(kind)["available"]
        self.perform("connect", kind, answer="replace", code=1, effects="")
        assert self.registry()["revision"] == 0
        first = self.perform("connect", kind, effects="w")
        assert first["connected"] and first["revision"] == 1 and not first["rotated"]
        original = self.registry()
        p, = original["providers"]
        assert p["endpoint"] == endpoints[kind] and p["protocolName"] == protocols[kind]
        assert p["authentication"] == p["routeID"] == p["id"] == provider and p["credentialRevision"] == 1
        assert self.available(kind)["connected"]
        self.perform("connect", kind, revision=0, answer=None, code=69, effects="")
        self.perform("models", kind, answer="login", code=1, effects="")
        assert not self.perform("models", kind, fault="empty", effects="g")["models"]
        self.perform("models", kind, fault="catalog-down", code=1, effects="g")
        entries = self.perform("models", kind, effects="g")["models"]
        assert [entry["id"] for entry in entries] == ([model, "unlisted-new", "deepseek-v4-pro"]
                                                       if kind == "deepseek" else [model])
        assert entries[0]["contextLimit"] == 8192 and entries[0]["outputLimit"] == 512
        if kind == "deepseek":
            assert [m["compatible"] for m in entries] == [True, False, False]
            self.perform("models", kind, fault="echo", code=1, effects="g")
            self.perform("add-batch", kind, "a", model, "one", "256", "b", "unlisted-new", "two", "256",
                         code=1, effects="g")
        else:
            assert entries[0]["reasoningCapabilities"] == (["low", "max"] if kind == "chatgpt" else ["low", "high", "max"])
        self.perform("add-batch", kind, "a", model, "one", "256", "b", "missing", "two", "256",
                     code=1, effects="g")
        self.perform("add-batch", kind, "a", model, "one", "256", "b", model, "two", "256",
                     code=1, effects="g")
        assert self.registry() == original
        saved = self.perform("add-batch", kind, "chosen", model, "标签", "256", effects="gw")
        assert saved["revision"] == 2 and saved["ids"] == ["chosen"]
        final = self.registry()
        row, = final["models"]
        assert row["name"] == "标签" and row["model"] == model and row["providerID"] == provider
        assert row["contextLimit"] == 8192 and row["advertisedOutputLimit"] == 512
        assert row["contextSource"] == "provider-model-inventory" and "capabilitiesRecord" not in row
        for field in ("authentication", "credentialID", "credentialRevision", "protocolName", "endpoint"):
            assert row[field] == p[field], field
        status = self.plain("account-status", kind)
        assert status["configured"] and status["linkedModels"] == 1 and status["revision"] == 2
        self.perform("logout", kind, code=1, answer="no", effects="")
        self.perform("logout", kind, code=1, fault="pinned", effects="p")
        self.perform("login", kind, code=1, fault="pinned", effects="p")
        removal = "od" if mac and kind == "deepseek" else "d"
        self.perform("logout", kind, code=1, fault="write-failed", effects=removal)
        assert self.available(kind)["connected"]
        logout = self.perform("logout", kind, effects=removal + ("l" if kind == "deepseek" else ""))
        assert not logout["signedIn"] and not self.available(kind)["signedIn"] and self.registry() == final
        assert not any(b"fixture-private-" in file.read_bytes() for file in self.root.rglob("*") if file.is_file())
        assert not list(self.root.glob("*.cancel"))
        print("PASS", kind, "official engine, login, catalog, strict selection, save, reconnect checks, pinned turn and logout")

    def rotate(self, kind):
        self.seed(kind)
        self.perform("connect", kind, effects="w")
        initial = self.registry()
        p = initial["providers"][0]
        p.update(name="private-provider", routeID="private-route", testModel="private-model",
                 retryPolicy=dict(mode="normal", maxRetries=2, backoff=dict(jitterRatio=0.2)))
        shared = {k: p[k] for k in ("credentialID", "credentialRevision", "endpoint", "authentication", "protocolName")}
        shared.update(providerID=p["id"], maxOutput=256, name="private-profile", systemPrompt="SECRET_PROMPT")
        rows = [
            dict(shared, id="legacy", model="legacy-w", contextLimit=8192, chatVisible=False),
            dict(shared, id="manual", model="manual-w", deploymentLimit=7168, contextSource="explicit-deployment",
                 contextBudget=6144),
            dict(shared, id="listed", model="listed-w", contextLimit=8192, inputLimit=7000, advertisedOutputLimit=512,
                 contextSource="provider-model-inventory", inputModalities=["text", "image"], contextBudget=6144),
            dict(shared, id="hasenv", model="env-w", contextLimit=8192, keyEnvironment="PRIVATE_KEY"),
            dict(shared, id="other", model="other-w", providerID="", credentialID="PRIVATE_REF", contextLimit=4096),
        ]
        configured = self.save(dict(initial, models=rows))
        self.perform("connect", kind, effects="w")
        unchanged = self.registry()
        assert unchanged["revision"] == configured["revision"] + 1
        for key in ("providers", "models"):
            assert unchanged[key] == configured[key]
        self.seed(kind, "B")
        assert not self.available(kind)["connected"]
        self.perform("add-batch", kind, "x", catalog_ids[kind], "name", "128", code=1, answer=None, effects="")
        self.perform("connect", kind, answer="connect", code=1, effects="")
        self.perform("connect", kind, answer="replace\0ignored", code=1, effects="")
        assert self.registry() == unchanged
        with self.tty("connect", kind) as shell:
            shell.wait(b"or Enter to decline: ")
            assert b"contextLimit=8192" in shell.screen and b"keep-local" in shell.screen
            assert b"key environment binding" in shell.screen and b"advertisedOutputLimit=512" in shell.screen
            assert b"deploymentLimit=7168" not in shell.screen
            receipt = shell.write("keep-local").result()
        assert receipt["rotated"] and receipt["retainedLocalLimits"] == 1
        new = self.registry()
        updated = new["providers"][0]
        generation = dict(credentialID=updated["credentialID"], credentialRevision=2)
        assert updated["credentialID"] != p["credentialID"] and updated == dict(p, **generation)
        expected = [dict(r, **generation) for r in rows[:4]] + [rows[4]]
        for key in ("contextLimit", "inputLimit", "advertisedOutputLimit", "inputModalities", "contextSource", "contextBudget"):
            expected[2].pop(key)
        for key in ("contextLimit", "keyEnvironment"):
            expected[3].pop(key)
        assert new["models"] == expected and self.available(kind)["connected"]
        with self.owned() as (_, store):
            assert sdk.dc_add_chat(store, b"limits", b"limits", b"")
            view = data(sdk.dc_workspace_request(store, encode(dict(op="chats.model.preview", chat="limits",
                                                                   target="legacy", revision=new["revision"]))))
            assert (view["contextSelected"], view["inputBudget"]) == (8192, 7424)
            effective = data(sdk.dc_workspace_request(store, encode(dict(op="config.model", id="legacy",
                                                                        revision=new["revision"]))))
            assert effective["desktop_credential_id"] == generation["credentialID"]
            assert effective["desktop_credential_revision"] == 2 and "desktop_context_advice" not in effective
        self.seed(kind, "C" if kind != "deepseek" else "A")
        result = self.perform("connect", kind, answer="replace", effects="w")
        assert result["retainedLocalLimits"] == 0
        cleared = self.registry()
        assert "contextLimit" not in cleared["models"][0]
        assert cleared["models"][1]["deploymentLimit"] == 7168 and cleared["models"][1]["contextBudget"] == 6144
        assert cleared["providers"][0]["credentialRevision"] == 3
        for r in cleared["models"][:4] + cleared["providers"]:
            r["credentialRevision"] = 2**63 - 1
        limit = self.save(cleared)
        self.seed(kind, "B")
        self.perform("connect", kind, code=1, answer=None, effects="")
        assert self.registry() == limit
        print("PASS", kind, "full arrays, same-generation save, rotation decline, keep-local, clear, manual limits and overflow")

    def deployment(self):
        self.seed("deepseek")
        self.perform("connect", "deepseek", effects="w")
        cfg = self.registry()
        provider = cfg["providers"][0]
        provider.pop("routeID")
        linked = {k: provider[k] for k in ("credentialID", "credentialRevision", "endpoint", "authentication", "protocolName")}
        linked.update(providerID="deepseek-account", id="confirmed", name="private-profile", model="deepseek-flash",
                      maxOutput=256, deploymentLimit=4096, contextSource="explicit-deployment", contextBudget=2048)
        cfg = self.save(dict(cfg, models=[linked]))
        with self.owned() as (_, store):
            verified = data(sdk.dc_confirm_model_deployment(store, b"confirmed", cfg["revision"],
                                                            encode(dict(contextLimit=4096, outputLimit=0))))
        row, = verified["models"]
        assert "deploymentCapabilitiesRecord" in row and row["deploymentLimit"] == 4096
        self.perform("connect", "deepseek", effects="w")
        same = self.registry()
        assert same["models"] == verified["models"] and same["providers"] == verified["providers"]
        self.seed("deepseek", "B")
        self.perform("connect", "deepseek", answer="keep-local", code=1, effects="")
        assert self.registry() == same
        self.perform("connect", "deepseek", answer="replace", effects="w")
        result = self.registry()
        assert "routeID" not in result["providers"][0]
        row, = result["models"]
        assert row["deploymentCapabilityIssue"] == "deployment_confirmation_invalidated"
        assert not {"deploymentCapabilitiesRecord", "deploymentLimit", "contextBudget"}.intersection(row)
        result["providers"][0]["keyEnvironment"] = "PRIVATE_KEY"
        row.update(contextLimit=8192, keyEnvironment="PRIVATE_KEY")
        bound = self.save(result)
        self.seed("deepseek")
        self.perform("connect", "deepseek", answer="keep-local", code=1, effects="")
        assert self.registry() == bound
        self.perform("connect", "deepseek", answer="replace", effects="w")
        current = self.registry()
        assert all("keyEnvironment" not in r for r in current["models"] + current["providers"])
        assert "contextLimit" not in current["models"][0]
        print("PASS deployment confirmation invalidated on rotation, no route invented, environment bindings removed together")

    def conflicts(self):
        self.seed("kimi")
        with self.tty("connect", "kimi") as shell:
            shell.wait(b"or Enter to decline: ")
            winner = self.save(self.registry())
            shell.write("connect").result(69)
        assert self.registry() == winner
        # 两个未授权的 ChatGPT 账号可具有相同的公开状态和失效时间。
        self.seed("chatgpt")
        with self.tty("logout", "chatgpt", fault="no-plan") as shell:
            shell.wait(b"or Enter to decline: ")
            self.seed("chatgpt", "B")
            shell.write("logout").result(69)
        assert (self.base / "chatgpt.generation").read_text() == "B" * 43 and "d" not in self.events()
        with self.tty("connect", "kimi") as shell:
            shell.wait(b"or Enter to decline: ")
            self.seed("kimi", "B")
            shell.write("connect").result(69)
        assert self.registry() == winner
        with self.tty("connect", "kimi") as shell:
            shell.wait(b"or Enter to decline: ")
            with self.owned():
                shell.write("connect").result(69)
        assert self.registry() == winner
        self.perform("connect", "kimi", fault="rejected", code=69, effects="w")
        assert self.registry() == winner
        self.perform("connect", "kimi", fault="lost-ack", code=1, effects="w")
        committed = self.registry()
        assert committed["revision"] == winner["revision"] + 1 and self.available("kimi")["connected"]
        with self.tty("logout", "kimi") as shell:
            shell.wait(b"or Enter to decline: ")
            with self.owned() as (lease, _):
                identities = data(sdk.dc_identity_request(lease, encode(dict(op="create", id="second",
                                  name="Second", kind="person", members=[]))))
                other = next(row for row in identities if row["id"] == "second")
                other_store = sdk.dc_open(os.fsencode(other["directory"]))
                assert other_store
                try:
                    data(sdk.dc_identity_request(lease, encode(dict(op="select", id="second", epoch=other["epoch"]))))
                finally:
                    sdk.dc_close(other_store)
            shell.write("logout").result(69)
        assert "d" not in self.events() and self.registry() == committed
        self.plain("account-status", "kimi", code=69)
        print("PASS writer contention, identity epoch, confirmation-time account and revision change, rejected and lost save reply")

    def session_edges(self):
        for kind in kinds:
            self.seed(kind)
            self.available(kind, fault="locked", code=1)
            self.perform("login", kind, fault="locked", code=1, answer=None, effects="")
        unavailable = self.available("chatgpt", fault="no-plan")
        assert unavailable["signedIn"] and not unavailable["planEnabled"] and not unavailable["available"]
        self.perform("connect", "chatgpt", fault="no-plan", code=1, answer=None, effects="")
        self.perform("models", "chatgpt", fault="no-plan", code=1, answer=None, effects="")
        for kind in ("kimi", "chatgpt"):
            expired = self.available(kind, fault="expired")
            assert expired["signedIn"] and not expired["credentialCurrent"] and not expired["available"]
            self.perform("connect", kind, fault="expired", code=1, answer=None, effects="")
            self.perform("connect", kind, effects="w")
            before = self.registry()
            self.perform("models", kind, fault="expired", effects="usg")
            assert self.available(kind)["connected"] and self.registry() == before
            self.perform("models", kind, fault="renew-denied", effects="u", code=1)
            assert self.registry() == before
        # Kimi 模块先剔除含控制符的行，命令仍须拦截能穿过该过滤的查询串。
        assert self.perform("models", "kimi", fault="control-id", effects="g")["models"] == []
        self.perform("models", "kimi", fault="invalid-id", code=1, effects="g")
        self.perform("logout", "deepseek", fault="remote-down", code=1, effects="odl" if mac else "dl")
        assert not self.available("deepseek")["signedIn"]
        self.perform("logout", "kimi", fault="no-op-write", code=1, effects="d")
        assert self.available("kimi")["signedIn"]
        self.perform("login", "kimi", fault="no-op-write", code=1, effects="ibes")
        assert self.available("kimi")["connected"]
        self.perform("login", "kimi", fault="readback", code=1, effects="ibes")
        assert self.available("kimi")["signedIn"] and not self.available("kimi")["connected"]
        print("PASS silent vault failure, absent plan, expiry, refresh preserves generation, malformed catalog, partial logout, no-op and uncertain writes")

    def selections(self):
        self.seed("kimi")
        self.perform("connect", "kimi", effects="w")
        before = self.registry()
        for invalid in [("bad id", "k3", "label", "128"), ("id", "k3?", "label", "128"),
                        ("id", "k3", "x\nignored", "128"), ("id", "k3", "label", "-1"),
                        ("id", "k3", "label", "4194305")]:
            self.perform("add-batch", "kimi", *invalid, code=64, answer=None, effects="")
        self.perform("add-batch", "kimi", "first", "k3.1-pro", "one", "513", code=1, effects="gw")
        pair = ("first", "k3.1-pro", "one", "256", "second", "k3-256k", "two", "128")
        self.perform("add-batch", "kimi", *pair, fault="two-models", code=1, answer="no", effects="")
        assert self.registry() == before
        receipt = self.perform("add-batch", "kimi", *pair, fault="two-models", effects="gw")
        assert receipt["ids"] == ["first", "second"] and receipt["revision"] == before["revision"] + 1
        saved = self.registry()
        first, second = saved["models"]
        assert first["advertisedOutputLimit"] == 512 and "contextLimit" not in first
        assert second["inputLimit"] == 196608 and second["contextLimit"] == 262144
        assert first["maxOutput"] == 256 and second["maxOutput"] == 128
        assert first["credentialID"] == second["credentialID"] == before["providers"][0]["credentialID"]
        self.perform("add-batch", "kimi", *pair, fault="two-models", code=1, effects="g")
        assert self.registry() == saved
        print("PASS argument bounds, catalog output limits, two selections with one revision, duplicate batch denied")

    def committed_login(self):
        self.seed("chatgpt")
        self.perform("connect", "chatgpt", effects="w")
        before = self.registry()
        index = len(self.events())
        with self.tty("login", "chatgpt", fault="late-cancel") as work:
            work.answer("login").wait(b"Press Enter or Ctrl-C")
            self.await_event(index, "v")
            work.write("")
            answer = work.result(1)
            assert "plan access" in answer["text"] and "cancelled" not in answer
        assert self.events()[index:].count("s") == 1 and self.registry() == before
        assert not self.available("chatgpt")["connected"]
        print("PASS cancellation after durable login cannot relabel missing plan access as a successful cancellation")

    def login_errors(self):
        for kind in kinds:
            self.seed(kind)
            self.perform("connect", kind, effects="w")
        before = self.registry()
        for kind, case, events in (
            ("kimi", "manual-code", "i"), ("kimi", "begin-down", "i"),
            ("kimi", "browser-failed", "ib"), ("kimi", "denied", "ibe"),
            ("chatgpt", "browser-failed", "mb"), ("chatgpt", "invalid-identity", "mbme"),
            ("deepseek", "browser-failed", "ibx"), ("deepseek", "write-failed", "ibmesx"),
        ):
            self.perform("login", kind, fault=case, code=1, effects=events)
            assert self.available(kind)["connected"] and self.registry() == before
        self.perform("login", "chatgpt", fault="login-without-plan", code=1, effects="mbmejks")
        assert self.registry() == before
        assert self.perform("login", "kimi", fault="pending", effects="ibees")["loginCompleted"]
        assert not self.available("kimi")["connected"] and self.registry() == before
        print("PASS rejected sign-in, missing prefilled URL, browser failure, OIDC nonce, write refusal, missing plan and Kimi pending poll")

    def migration(self):
        before = self.registry()
        self.perform("migrate", "kimi", answer=None, code=64, effects="")
        self.perform("migrate", "deepseek", answer="no", code=1, effects="")
        self.perform("migrate", "deepseek", fault="legacy-denied", code=1, effects="t")
        self.perform("migrate", "deepseek", fault="legacy-missing", code=1, effects="t")
        migrated = self.perform("migrate", "deepseek", effects="ts")
        assert migrated["migrated"] and migrated["available"] and not migrated["connected"]
        self.perform("migrate", "deepseek", code=1, answer=None, effects="")
        self.perform("logout", "deepseek", fault="legacy-denied", code=1, effects="o")
        assert self.available("deepseek")["available"]
        self.perform("logout", "deepseek", effects="odl")
        assert not self.available("deepseek")["available"] and self.registry() == before
        print("PASS macOS DeepSeek legacy migration, refusal, visibility, occupied destination and dual deletion boundaries")

    def cancellation(self):
        for kind in kinds:
            self.seed(kind)
            self.perform("connect", kind, effects="w")
        before = self.registry()
        for kind in kinds:
            with self.tty("login", kind, fault="waiting") as work:
                work.answer("login").wait(b"Press Enter or Ctrl-C")
                assert self.plain("account-status", kind)["configured"]
                self.available(kind, code=69)
                self.perform("cancel", kinds[(kinds.index(kind) + 1) % 3], answer=None, code=1, effects="")
                self.perform("cancel", kind, answer="no", code=1)
                assert self.perform("cancel", kind)["cancelRequested"]
                result = work.result()
                assert result["cancelled"] and not result["loginCompleted"]
            self.perform("cancel", kind, code=1, answer=None, effects="")
            assert self.available(kind)["connected"] and self.registry() == before
            assert not list(self.root.glob("*.cancel"))
        for how in ("enter", "signal", "bad-state"):
            with self.tty("login", "chatgpt", fault="bad-state" if how == "bad-state" else "waiting") as work:
                work.answer("login").wait(b"Press Enter or Ctrl-C")
                if how == "bad-state":
                    time.sleep(.45)
                if how == "signal":
                    work.p.send_signal(signal.SIGINT)
                else:
                    work.write("")
                assert work.result()["cancelled"]
        with self.tty("login", "deepseek", fault="waiting") as old:
            self.tty_cancel_later("deepseek", old)
        i = len(self.events())
        with self.tty("login", "deepseek", fault="slow-exchange") as work:
            work.answer("login").wait(b"Press Enter or Ctrl-C")
            self.await_event(i, "e")
            work.write("")
            assert work.result()["cancelled"]
        assert "s" not in self.events()[i:] and self.available("deepseek")["connected"]
        i = len(self.events())
        with self.tty("add-batch", "deepseek", "m", "deepseek-flash", "test", "128",
                      fault="slow-catalog") as work:
            work.answer("add").wait(b"Press Enter or Ctrl-C")
            self.await_event(i, "g")
            work.write("")
            work.result(1)
        assert self.registry() == before and "w" not in self.events()[i:]
        guard = self.base / "unrelated"
        guard.write_text("do not touch")
        alias = self.root / ".dunlin-login-kimi.cancel"
        alias.symlink_to(guard)
        self.perform("cancel", "kimi", answer=None, code=1, effects="")
        self.perform("login", "kimi", code=1, effects="")
        assert alias.is_symlink() and guard.read_text() == "do not touch"
        print("PASS foreground Enter and SIGINT, separate terminal, stale and wrong-account cancellation, bad state, late exchange/catalog and symlink guard")

    def await_event(self, index, marker):
        until = time.monotonic() + 5
        while marker not in self.events()[index:]:
            assert time.monotonic() < until, marker
            time.sleep(.02)

    def tty_cancel_later(self, kind, old):
        old.answer("login").wait(b"Press Enter or Ctrl-C")
        with self.tty("cancel", kind) as delayed:
            delayed.wait(b"or Enter to decline: ")
            old.write("")
            assert old.result()["cancelled"]
            with self.tty("login", kind, fault="waiting") as current:
                current.answer("login").wait(b"Press Enter or Ctrl-C")
                delayed.write("cancel").result(1)
                assert current.p.poll() is None
                current.write("")
                assert current.result()["cancelled"]


def run_cases():
    print("RUN", datetime.datetime.now(datetime.timezone.utc).isoformat(), "macOS" if sys.platform == "darwin" else sys.platform)
    actions = [("scopes",)]
    if fixture:
        assert fixture != cli
        received = subprocess.check_output([fixture, "help"], env=dict(os.environ, Q21_ACCOUNTS_PROBE="1"),
                                           stderr=subprocess.PIPE, timeout=6)
        assert received == b"isolated official account fixture v1\n", "refusing to exercise a non-fixture binary"
        actions += [("rotate", kind) for kind in kinds] + [("deployment",), ("conflicts",), ("session_edges",)]
        actions += [("lifecycle", kind) for kind in kinds] + [("selections",), ("login_errors",),
                                                            ("cancellation",), ("committed_login",)]
        if mac:
            actions.append(("migration",))
    for action, *args in actions:
        with tempfile.TemporaryDirectory(prefix="dl-accounts-") as base:
            getattr(Case(Path(base)), action)(*args)
    print("PASS", len(actions), "isolated groups, no live account, provider network, model, OS vault or external browser")


if __name__ == "__main__":
    run_cases()
