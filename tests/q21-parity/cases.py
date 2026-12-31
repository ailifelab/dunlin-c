"""人工从使用者视角定义只读期望。多参数形态分别检查，绝不从运行输出学习期望。"""
from fixture import CAPTION, DRAFT, FILE, GOAL, JOB, NOTE, PLAN, PROMPT, QUEUE, digest

BUDGET = "--stdin --revision 1 history-budget first m"
ADVICE = "--revision 1 profile-advice m first"
QUERIES = {
    "plugin-catalog": {"sources": []},
    "plugin-community-list": {"sources.0.id": "dunlin-common", "sources.1.id": "dshseek"},
    "skill-catalog": {"sources": []},
    "knowledge-index-settings": {"enabled": False, "bytes": 0, "overQuota": False},
    ADVICE: {"revision": 1, "id": "m", "chat": "first", "measure": "heuristic-token-estimate"},
    BUDGET: {"revision": 1, "model": "m", "chat": "first", "measure": "heuristic-token-estimate"},
}
OFFLINE = ["status nojob", "request noid", "wait nojob 1", "queue-live buffer", "catalog"]
INVALID = {
    "session missing": 1, "agent-show missing": 1, "history-tool first 10": 1, "knowledge-get missing": 1,
    "project-preview proj file missing.txt": 1, "schedule-detail later missing": 1,
    "models 0 101": 64, "project-show proj path": 64, "session-workspace first path": 64,
    "project-preview proj file ../notallowed": 64, "profile-advice m first": 64,
    "--revision 2 profile-advice m first": 69, "--config absent session first": 64,
    "--permissions agent session first": 64, "--approval-default no permissions first": 64,
    "--stdin permissions first": 64, "--revision 1 session first": 64,
}
PRIVATE = {"draft": DRAFT, "agent-show": JOB, "goal-detail": GOAL, "schedule-detail": PROMPT,
           "plan-draft": PLAN}
FORBIDDEN = [CAPTION, FILE, NOTE, "Q21_CHANGED_", "Q21_PRIVATE_DOCUMENT", "Q21_INSTRUCTIONS",
             "Q21_SYSTEM", "Q21_ROUTE", "127.0.0.1", "credentialID", "systemPrompt"]


def views(seed):
    profile = {"profile.id": "m", "profile.model": "test-text", "profile.providerID": "p",
               "profile.maxOutput": 512, "revision": 1}
    doc_hash = digest(b"harbour Q21_PRIVATE_DOCUMENT")
    cases = {
        "identity-current": {"epoch": 1, "current.selected": True, "current.id": "local"},
        "identity-list 0 1": {"identities.0.id": "local", "identities.0.kind": "person", "has_more": False},
        "providers": {"providers.0.id": "p", "models.0.providerID": "p", "revision": 1},
        "providers 0 1": {"providers.0.routeID": "sample", "has_more": False},
        "models 0 1": {"models.0.id": "m", "models.0.name": "合成", "next_offset": 1},
        "models 1 1": {"models": [], "has_more": False},
        "model m": profile, "model sample test-text": profile,
        "profile-provider p": {"provider.id": "p", "provider.routeID": "sample", "provider.authentication": "none"},
        "profile-capabilities m": dict(profile, **{"profile.hasPrompt": True, "profile.serviceObserved": False}),
        "profile-budget m 100": {"id": "m", "maximumWindow": 8192, "outputReserve": 512, "canFit": True},
        "profile-default": {"defaultProfileID": "", "available": False, "revision": 1},
        "sessions 0 1": {"chats.0.id": "first", "chats.0.pinned": True, "next_offset": 1, "has_more": True},
        "session first": {"session.id": "first", "session.title": "样本first", "session.project": "proj",
                          "session.model": "m", "session.active": False, "session.archived": False},
        "session archived": {"session.archived": True, "session.id": "archived"},
        "session-search first pinned true": {"chats.0.id": "first", "next_offset": 1},
        "session-search first archived true": {"chats": []},
        "session-search archived true": {"chats.0.id": "archived", "next_offset": 1},
        "session-search first in messages": {"hits": [], "has_more": False},
        "session-workspace first": {"workspace.project": "proj", "workspace.bound": True, "workspace.available": True},
        "projects": {"projects.0.id": "proj", "projects.0.name": "项目样本", "has_more": False},
        "project proj": {"project.id": "proj", "project.revision": 1, "project.policy": "readOnly"},
        "project-search 样本 policy readOnly": {"projects.0.id": "proj", "projects.0.model": "m"},
        "project-search policy noTools": {"projects": []},
        "project-show proj": {"project.referenceCount": 1, "project.instructionBytes": len(b"Q21_INSTRUCTIONS")},
        "project-references proj": {"references.0.state": "current", "references.0.baselineSHA": digest(FILE.encode()),
                                    "references.0.currentSHA": digest(FILE.encode())},
        "project-preview proj file sample.txt": {"sha256": digest(FILE.encode()), "bytes": len(FILE.encode())},
        "project-preview proj list": {"files.0.path": "sample.txt", "files.0.directory": False},
        "draft first": {"draft": DRAFT, "bytes": len(DRAFT.encode()), "chat": "first"},
        "messages first": {"chat": "first", "messages": [], "has_more": False},
        "permissions first": {"chat": "first", "mode": "agent"},
        "permissions buffer": {"chat": "buffer", "mode": "request"},
        "progress first": {"progress.active": False, "progress.todos": [], "progress.hasHistory": False},
        "attachment-list buffer": {"count": 1, "items.0.name": "note.txt", "items.0.format": "text",
                                   "items.0.sha256": digest(NOTE.encode())},
        "queue-list buffer": {"count": 1, "items.0.id": QUEUE, "items.0.version": digest(CAPTION.encode()),
                              "items.0.attachmentCount": 0, "items.0.bytes": len(CAPTION.encode())},
        "queue-list first": {"count": 0, "items": []},
        "goal todo": {"goal.phase": "active", "goal.maxGoalRounds": 3, "goal.roundsStarted": 0},
        "goal-detail todo": {"goal.id": seed.goal["id"], "goal.objective": GOAL},
        "goal-history todo": {"goal.id": seed.goal["id"], "rounds": []},
        "plan-status first": {"active": False, "wanted": False},
        "plan-draft first": {"draftRevision": 1, "plan": PLAN},
        "plan-history first": {"items": []},
        "schedules later": {"schedules.0.id": seed.reminder["id"], "schedules.0.state": "active"},
        "schedule-detail later " + seed.reminder["id"]: {"schedule.prompt": PROMPT, "schedule.title": "未到期提示",
                                                          "schedule.timing.seconds": 86400},
        "schedule-due later": {"schedules": [], "has_more": False},
        "schedule-paused later": {"schedules": [], "has_more": False},
        "schedule-history later": {"receipts": [], "has_more": False},
        "knowledge-collections": {"collections.0.scope": "global", "collections.1.scopeID": "proj"},
        "knowledge-list": {"rows.0.id": "doc", "rows.0.sourceHash": doc_hash, "hasMore": False},
        "knowledge-list project:proj": {"rows": []},
        "knowledge-get doc": {"kind": "document", "revision": 1, "sourceHash": doc_hash, "scope": "global"},
        "knowledge-search global harbour": {"retrieval": "lexical", "rows.0.sourceLocation.document": "doc",
                                             "rows.0.sourceHash": doc_hash},
        "--stdin knowledge-search global": {"retrieval": "lexical", "rows.0.sourceLocation.document": "doc"},
        "knowledge-search global missing": {"rows": []},
        "knowledge-memory-list": {"rows": []},
        "knowledge-memory-search global harbour": {"rows": [], "retrieval": "lexical"},
        "knowledge-memory-subjects": {"subjects.0.id": "local", "subjects.0.kind": "person"},
        "knowledge-memory-source first": {"chat": "first", "enabled": True},
        "knowledge-index-status": {"enrolled": False, "paused": False, "pending": 0},
        "agent-show job": {"job.id": "job", "job.state": "queued", "job.task": JOB},
        "agent-native proj": {"project": "proj", "jobs": []},
        "agent-history first": {"items": [], "chat": "first"},
        "team-members proj": {"project": "proj", "members": []},
        "team-progress proj": {"items.0.job": "job", "items.0.jobState": "queued", "items.0.active": False},
        "team-messages proj": {"project": "proj", "messages": []},
        "history-index status": {"documents": 0, "paused": False, "available": True},
        "--stdin history-retrieve": {"items": [], "atLimit": False},
        "receipt-pending": {"items": [], "atLimit": False},
        "receipt-status": {"operations": 0, "pendingStages": 0},
        "trace-status": {"segments": 0, "payloadBytes": 0, "available": True},
        "recovery-inspect first": {"chat": "first", "active": False, "pending": False, "unknownCount": 0},
        "plugin-list": {"plugins": []}, "plugin-faults": {"faults": []},
        "plugin-policy": {"isolateNetworkFailure": False, "isolateRateLimit": False},
        "plugin-compat-status": {"enabled": False, "state": "off"},
        "plugin-compat-history": {"transitions": []}, "skill-list": {"skills": [], "scope": "global"},
        "skill-draft-list": {"items": []}, "mcp-list": {"servers": [], "revision": 1},
    }
    for kind in ("kimi", "deepseek", "chatgpt"):
        cases["account-status " + kind] = {"account": kind, "configured": False, "linkedModels": 0}
    for view in ("grants", "actions", "receipts"):
        cases[view + " first"] = {"chat": "first", view: [], "has_more": False}
    for view in ("history-context", "history-progress", "history-outcomes", "history-tools",
                 "receipt-list", "trace-segments"):
        cases[view + " first"] = {"chat": "first", "items": []}
    for view in ("agent-list", "agent-next", "agent-pending", "agent-tree"):
        cases[view + " proj"] = {"jobs.0.id": "job", "jobs.0.policy": "readOnly", "jobs.0.state": "queued"}
    return cases
