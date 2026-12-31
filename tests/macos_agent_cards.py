"""直接编译生产卡片排序，覆盖协作成员超出任务页、同名标识及分支结算。"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
scratch = Path(sys.argv[1]).resolve()
assert __debug__ and sys.platform == "darwin" and (root / "build").resolve() in scratch.parents
source = (root / "dunlin-copilot/macos/Sources/DunlinApp/Agent/AgentCollaborationView.swift").read_text()
job = source[source.index("struct AgentJob:"):source.index("  var canInterrupt:")] + "}\n"
cards = source[source.index("private struct AgentMember:"):source.index("struct AgentJobOrigin:")]
probe = "import Foundation\n" + job + cards + r"""
@main private enum Check {
  static func main() throws {
    func job(_ n: Int, _ state: String, parent: String = "", origin: String = "") throws -> AgentJob {
      let row: [String: Any] = ["id": "j\(n)", "chat": "c\(n)", "parent": parent, "project": "test",
        "forkSource": origin, "state": state, "task": "t\(n)", "model": "", "outcome": "",
        "sequence": n, "generation": n]
      return try JSONDecoder().decode(AgentJob.self, from: JSONSerialization.data(withJSONObject: row))
    }
    let members = (1...205).map { AgentMember(id: "c\($0)", title: "C") } + [AgentMember(id: "j1", title: "C")]
    let jobs = try (1...100).reversed().map { n in
      try job(n, [1:"running", 26:"cancel_requested", 27:"waiting", 32:"queued", 95:"cancelled"][n]
        ?? "succeeded", parent: n == 33 ? "j1" : "", origin: n == 95 ? "root" : "")
    }
    let ids = AgentGridCard.ordered(jobs: jobs, members: members, selected: "root").map(\.id)
    precondition(Array(ids.prefix(5)) == ["job:j27","job:j26","job:j1","job:j95","member:c101"])
    precondition(ids.count == 205 && Set(ids).count == ids.count)
    precondition(!ids.contains("job:j33") && !ids.contains("member:c33") && ids.contains("member:j1"))
    precondition(ids.contains("job:j32") && jobs.last?.sequence == 1)
    print("PASS active, waiting and stopping before members, completed fork retained, page cursor unchanged")
    let none = AgentGridCard.ordered(jobs: jobs, members: members, selected: nil).map(\.id)
    precondition(none[3] == "member:c101" && none.last == "job:j2" && Set(none) == Set(ids))
    let chat = AgentGridCard.ordered(jobs: jobs, members: members, selected: "c3").map(\.id)
    precondition(chat[3] == "job:j3" && Set(chat) == Set(ids))
    precondition(AgentGridCard.ordered(jobs: [], members: members, selected: "").count == members.count)
    print("PASS 206 members, 100 jobs, no duplicate or hidden tasks, child excluded, stable keys")
  }
}
"""
with tempfile.TemporaryDirectory(dir=scratch) as folder:
    path = Path(folder)
    env = dict(os.environ, HOME=folder, CFFIXED_USER_HOME=folder, TMPDIR=folder + "/")
    text, binary = path / "Probe.swift", path / "Probe"
    text.write_text(probe)
    subprocess.run(["xcrun", "swiftc", "-parse-as-library", "-module-cache-path", scratch / "mcache",
                    text, "-o", binary], env=env, check=True, cwd=path)
    subprocess.run([binary], env=env, check=True, cwd=path, timeout=15)
