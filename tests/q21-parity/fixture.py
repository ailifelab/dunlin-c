"""只在新建私有目录建立合成桌面，保留 C 写者与随后冷读两个阶段。"""
import ctypes as C
from contextlib import contextmanager
from hashlib import sha256
import json
import os
from pathlib import Path
import tempfile

BASE = Path(__file__).resolve().parents[2]
SCRATCH = BASE / ".tmp/q21-parity"
QUEUE = "abcd1234-1234-4321-abcd-1234567890ab"
CAPTION = "Q21_PENDING_不可投递"
FILE = "Q21_FILE_仅供本地预览"
DRAFT = "草稿 Q21_DRAFT\n保留空行\n"
NOTE = "Q21_ATTACHMENT_纯文本"
GOAL = "Q21_GOAL_待用户启动"
PLAN = "# Q21_PLAN_未提交"
PROMPT = "Q21_REMINDER_未到期"
JOB = "Q21_JOB_未运行"


def digest(data):
    return sha256(data).hexdigest()


def check(ok, why):
    if not ok:
        raise ValueError(why)


@contextmanager
def isolated():
    # 不允许调用者指定现有身份根，所有子进程只继承这份最小环境。
    check(SCRATCH.resolve() == SCRATCH, "隔离目录不能含符号链接")
    SCRATCH.mkdir(parents=True, exist_ok=True, mode=0o700)
    old = os.getcwd()
    saved = dict(os.environ)
    mask = os.umask(0o077)
    try:
        with tempfile.TemporaryDirectory(dir=str(SCRATCH), prefix="view-") as name:
            base = Path(name)
            os.environ.clear()
            os.environ.update(PATH="/usr/bin:/bin", LANG="en_US.UTF-8", TZ="UTC")
            for key in ("HOME", "TMPDIR", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME",
                        "XDG_STATE_HOME", "XDG_RUNTIME_DIR"):
                path = base / key
                path.mkdir(mode=0o700)
                os.environ[key] = str(path)
            os.environ["CFFIXED_USER_HOME"] = os.environ["HOME"]
            os.chdir(name)
            try:
                yield base
            finally:
                os.chdir(old)
    finally:
        os.environ.clear()
        os.environ.update(saved)
        os.umask(mask)


class Seed:
    def __init__(self, base, library):
        self.base = base
        self.root = base / "desktop"
        self.project = base / "project"
        for path in (self.root, self.project):
            path.mkdir(mode=0o700)
        self.doc = self.project / "sample.txt"
        self.doc.write_bytes(FILE.encode())
        self.lib = C.CDLL(str(library))
        p, s, i = C.c_void_p, C.c_char_p, C.c_int
        for fn, args, result in (
            ("dc_identity_open", [s], p), ("dc_identity_close", [p], None),
            ("dc_open", [s], p), ("dc_close", [p], None), ("dc_free", [p], None),
            ("dc_bind_identity", [p, s], i), ("dc_add_chat", [p, s, s, s], i),
            ("dc_workspace_request", [p, s], p), ("dc_knowledge_call", [p, s], p),
            ("dc_chat_draft_request", [p, s], p),
            ("dc_attachment_stage", [p, s, s, s, s, i, s, C.c_size_t], p),
        ):
            entry = getattr(self.lib, fn)
            entry.argtypes, entry.restype = args, result

    def data(self, ptr, name):
        check(ptr, name + " 缺应答")
        try:
            result = json.loads(C.string_at(ptr))
        finally:
            self.lib.dc_free(ptr)
        check(result.get("ok") is True, (name, result.get("error")))
        return result.get("data")

    def call(self, op, **fields):
        method = (self.lib.dc_chat_draft_request if op.startswith("chat.followups.") else
                  self.lib.dc_knowledge_call if op.startswith("knowledge.") else self.lib.dc_workspace_request)
        return self.data(method(self.db, json.dumps(dict(op=op, **fields)).encode()), op)

    @contextmanager
    def writer(self):
        lib = self.lib
        catalog = lib.dc_identity_open(bytes(self.root))
        check(catalog, "无法创建合成身份")
        try:
            self.db = lib.dc_open(bytes(self.root))
            check(self.db, "无法创建合成会话库")
            try:
                check(lib.dc_bind_identity(self.db, b"local"), "合成身份绑定失败")
                self.prepare()
                yield
            finally:
                lib.dc_close(self.db)
                self.db = None
        finally:
            lib.dc_identity_close(catalog)

    def prepare(self):
        # 不设凭据，不启动模型、索引服务和原生任务服务。端点只作为不可外显的字段。
        api = dict(endpoint="http://127.0.0.1:9/Q21_ROUTE", protocolName="chat", authentication="none")
        self.config = self.call("config.save", revision=0,
                                providers=[dict(api, id="p", name="本地", routeID="sample")],
                                models=[dict(api, id="m", name="合成", model="test-text", providerID="p",
                                             maxOutput=512, contextLimit=8192, systemPrompt="Q21_SYSTEM")])
        self.call("projects.create", id="proj", name="项目样本", path=str(self.project), model="m",
                  policy="readOnly", context=["sample.txt"], instructions="Q21_INSTRUCTIONS",
                  contextVersions={"sample.txt": digest(FILE.encode())})
        for chat in ("first", "archived", "todo", "later", "buffer"):
            check(self.lib.dc_add_chat(self.db, chat.encode(), ("样本" + chat).encode(), bytes(self.project)),
                  "新建会话失败")
            self.call("chats.update", id=chat, field="model", value="m")
        for key, value in (("pinned", True), ("draft", DRAFT)):
            self.call("chats.update", id="first", field=key, value=value)
        self.call("chats.update", id="archived", field="archived", value=True)
        self.call("permissions.set", chat="first", mode="agent")
        self.goal = self.call("goal.create", chat="todo", objective=GOAL, maxGoalRounds=3)
        self.call("plan.draft.save", chat="first", draftRevision=0, plan=PLAN)
        self.reminder = self.call("schedule.create", chat="later", title="未到期提示", prompt=PROMPT,
                                  timing=dict(kind="after", seconds=86400))
        self.call("chat.followups.enqueue", chat="buffer", id=QUEUE, text=CAPTION)
        self.data(self.lib.dc_attachment_stage(self.db, b"buffer", None, b"note.txt", b"clipboard",
                                               2, NOTE.encode(), len(NOTE.encode())), "dc_attachment_stage")
        self.call("knowledge.add", id="doc", scope="global", scopeID="", name="资料",
                  text="harbour Q21_PRIVATE_DOCUMENT")
        self.call("agents.create", id="job", project="proj", model="m", revision=1, task=JOB)
