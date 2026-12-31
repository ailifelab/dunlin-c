"""在 Xcode 的单个验收项目内分会话运行真机用例。拒绝接管已有的普通项目。"""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re

from cli_desktop_controls import cli, sdk, data, encode
from macos_command_product import Command, Peer, project

ROOT = Path(__file__).resolve().parents[1] / "build" / "macos-acceptance"
MARK = b"DunlinCopilot-Acceptance-v1\n"


def check_root(base):
    assert __debug__ and base == ROOT == ROOT.resolve()
    marker = base / ".dunlin-acceptance"
    if not base.exists():
        base.mkdir(mode=0o700)
        marker.write_bytes(MARK)
        for name in ("state", "files", "window-home"):
            (base / name).mkdir(mode=0o700)
    assert not marker.is_symlink() and marker.read_bytes() == MARK
    for name in ("state", "files", "window-home", "isolated"):
        folder = base / name
        assert folder.resolve() == folder
    assert not (base / "state" / "command-server.json").exists()


@contextmanager
def workspace(state):
    catalog = sdk.dc_identity_open(os.fsencode(state))
    store = sdk.dc_open(os.fsencode(state))
    assert catalog and store
    try:
        def call(op, **kwargs):
            return data(sdk.dc_workspace_request(store, encode(dict(op=op, **kwargs))))
        yield store, call
    finally:
        sdk.dc_close(store)
        sdk.dc_identity_close(catalog)


class Session(Command):
    def __init__(self, base, port, budget, retry, session):
        assert re.fullmatch(r"[a-z][a-z0-9-]{1,32}", session)
        self.base, self.state, self.budget = base, base / "state", budget
        self.work = self.readonly = base / "files"
        self.session = session
        self.argv = [cli, "--desktop-data", str(self.state), "--identity", "local", "--json"]
        self.requests, self.summaries, self.reviews, self.errors, self.stopping = [], [], [], [], False
        self.resolve = None
        first = not (self.state / "conversations.sqlite").exists()
        if first:
            self.call("identity-init")
        with workspace(self.state) as (store, call):
            profiles = call("config.list")
            assert all(v["id"] in ("model", "reasoned") for v in profiles["models"])
            assert all(v["id"] in ("fixture", "cpplocal") and v["endpoint"].startswith("http://127.0.0.1:")
                       for v in profiles["providers"])
            projects = call("projects.list")
            if projects:
                previous, = projects
                assert previous["id"] == "acceptance" and previous["path"] == str(self.work)
            assert not self.query("SELECT id FROM chats WHERE id=?", session)
            route = dict(endpoint=f"http://127.0.0.1:{port}/v1", protocolName="chat", authentication="none")
            provider = dict(route, id="fixture", name="Fixture", routeID="loop")
            model = dict(route, id="model", name="Local", model="local", providerID="fixture",
                         contextLimit=65536, contextBudget=budget, maxOutput=256)
            self.revision = profiles["revision"]+1
            assert call("config.save", providers=[provider], models=[model],
                        revision=profiles["revision"])["revision"] == self.revision
            # 回环端口变化会使上一个部署的窗口信息过期。先保存新路由，再向该路由声明实测预算。
            current = call("config.list")
            expected = {"contextLimit": 65536, "contextBudget": budget, "maxOutput": 256}
            if any(current["models"][0].get(k) != v for k, v in expected.items()):
                assert current["revision"] == self.revision and current["models"][0]["endpoint"] == route["endpoint"]
                self.revision += 1
                assert call("config.save", providers=[provider], models=[model],
                            revision=current["revision"])["revision"] == self.revision
                current = call("config.list")
            assert all(current["models"][0].get(k) == v for k, v in expected.items()), current
            print("CONFIRMED", self.revision, expected, flush=True)
            read = session.startswith(("cli-", "gui-"))
            policy = "readOnly" if read else "ask"
            if not projects:
                call("projects.create", id="acceptance", name="Dunlin macOS 验收",
                     path=str(self.work), model="model", policy=policy, instructions="", context=[])
            elif previous["policy"] != policy:
                call("projects.update", **dict(previous, policy=policy))
            assert sdk.dc_add_chat(store, session.encode(), session.encode(), os.fsencode(self.work))
            call("chats.update", id=session, field="model", value="model")
            call("chats.update", id=session, field="project", value="acceptance")
            call("permissions.set", chat=session, mode="agent" if read else "request")
        (self.state / "settings.json").write_text(json.dumps(dict(context=dict(
            automatic=True, strategy="semantic", retainTurns=2, threshold=.25, summaryOutput=256))))
        self.prior = self.other_sessions()

    def other_sessions(self):
        # 仅排除本轮显式会话与通过完整任务清单核验的新建子会话。
        ids = [self.session, *sorted(getattr(self, "agent_chats", set()))]
        marks = ",".join("?" for _ in ids)
        return [self.query(f"SELECT * FROM {table} WHERE chat NOT IN ({marks}) ORDER BY {order}", *ids)
                for table, order in (("tool_records", "id"), ("compact_memory", "chat,seq,digest"))] + [
            self.query(f"SELECT id,state FROM chats WHERE id NOT IN ({marks}) ORDER BY id", *ids)]


@contextmanager
def single_project(session, budget, peer=Peer):
    check_root(Path(os.environ["DUNLIN_COMMAND_KEEP"]))
    def create(*args):
        return Session(*args, session)
    with project(session, budget, peer=peer, factory=create) as case:
        print("SESSION", case.session, case.state, flush=True)
        try:
            yield case
        finally:
            assert case.other_sessions() == case.prior, "其他会话内容、工具或索引改变"
            print("UNCHANGED", len(case.prior[-1]), "other sessions", flush=True)
