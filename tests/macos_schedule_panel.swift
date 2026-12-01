import AppKit
import SwiftUI

@main struct SchedulePanelFixture {
  @MainActor static func main() {
    let app = NSApplication.shared
    app.setActivationPolicy(.regular)
    app.finishLaunching()
    let store = WorkspaceStore()
    let content = ChatScheduleButton().environmentObject(store).frame(width: 620, height: 510)
    let window = NSWindow(contentViewController: NSHostingController(rootView: content))
    window.title = "Dunlin Schedule Panel Fixture"
    window.center()
    window.makeKeyAndOrderFront(nil)
    FileHandle.standardError.write(Data("Opened owned fixture window\n".utf8))
    Task {
      await exercise(store)
      exit(EXIT_SUCCESS)
    }
    withExtendedLifetime(window) { app.run() }
  }

  private struct Row: Decodable {
    struct Timing: Decodable {
      let kind: String
      let timeZone: String?
    }
    let id: String
    let title: String
    let prompt: String
    let revision: Int64
    let targetMs: Int64
    let timing: Timing
  }

  private static func accessibility(_ helper: String, _ arguments: [String]) async -> (Int32, String) {
    await Task.detached {
      let process = Process()
      process.executableURL = URL(fileURLWithPath: helper)
      process.arguments = [String(getpid())] + arguments
      let pipe = Pipe()
      process.standardOutput = pipe
      process.standardError = pipe
      do { try process.run() } catch { return (-1, error.localizedDescription) }
      let output = pipe.fileHandleForReading.readDataToEndOfFile()
      process.waitUntilExit()
      return (process.terminationStatus, String(decoding: output, as: UTF8.self))
    }.value
  }

  @MainActor private static func exercise(_ store: WorkspaceStore) async {
    guard let helper = ProcessInfo.processInfo.environment["DUNLIN_TEST_SCHEDULE_AX"] else {
      fatalError("Missing owned accessibility helper")
    }
    for _ in 0..<300 {
      if store.chatCatalogLoaded && store.configurationReady && !store.creatingChat { break }
      try? await Task.sleep(for: .milliseconds(35))
    }
    let previous = store.selected
    precondition(store.openChat("visible"))
    store.selectChat(from: previous, to: "visible")

    func control(_ id: String, _ action: String, _ args: [String] = []) async {
      for _ in 0..<65 {
        let (status, _) = await accessibility(helper, [id, action] + args)
        if status == 0 {
          FileHandle.standardError.write(Data("AX \(action) \(id)\n".utf8))
          return
        }
        try? await Task.sleep(for: .milliseconds(60))
      }
      let (_, details) = await accessibility(helper, ["schedule.open", "dump"])
      fatalError("Could not \(action) \(id)\n\(details)")
    }
    func list() async -> [Row] {
      await withCheckedContinuation { callback in
        store.workspaceRequest(["op": "schedule.list", "chat": "visible"], as: [Row].self) { reply in
          precondition(reply.ok)
          callback.resume(returning: reply.data ?? [])
        }
      }
    }

    await control("schedule.open", "press")
    await control("此聊天暂无定时任务。", "exists")
    await control("schedule.new", "press")
    await control("schedule.title", "set", ["Fixture reminder"])
    await control("schedule.prompt", "set", ["Owned native SwiftUI instruction"])
    await control("schedule.seconds", "set", ["0"])
    await control("schedule.save", "press")
    await control("时间规则无效。请检查时间、时区或间隔。", "exists")
    let invalidRows = await list()
    precondition(invalidRows.isEmpty)
    await control("schedule.seconds", "set", ["3600"])
    await control("schedule.save", "press")
    await control("Fixture reminder", "exists")
    let created = await list()
    precondition(created.count == 1 && created[0].prompt == "Owned native SwiftUI instruction")

    await control("schedule.edit", "press")
    await control("schedule.title", "set", ["Updated fixture reminder"])
    await control("schedule.save", "press")
    await control("Updated fixture reminder", "exists")
    let edited = await list()
    precondition(edited.count == 1 && edited[0].id == created[0].id)
    precondition(edited[0].revision == created[0].revision + 1 && edited[0].targetMs == created[0].targetMs)

    await control("schedule.cancel", "press")
    await control("取消定时任务", "press")
    await control("此聊天暂无定时任务。", "exists")
    for (kind, choice) in [("at", "指定时刻"), ("every", "固定间隔"), ("daily", "每天"),
                           ("weekly", "每周"), ("cron", "Cron")] {
      await control("schedule.new", "press")
      await control("schedule.title", "set", [kind])
      await control("schedule.prompt", "set", ["Owned calendar input"])
      await control("schedule.kind", "press")
      await control(choice, "choose")
      await control("schedule.kind", "value", [choice])
      if kind != "every" { await control("schedule.zone", "set", ["Etc/uTc"]) }
      if kind == "at" { await control("schedule.time", "set", ["09:15"]) }
      if kind == "every" { await control("schedule.seconds", "set", ["7200"]) }
      await control("schedule.save", "press")
      await control("schedule.new", "exists")
      let rows = await list()
      precondition(rows.contains {
        $0.title == kind && $0.timing.kind == kind && $0.timing.timeZone == (kind == "every" ? nil : "UTC")
      },
                   "Expected \(kind), observed \(rows.map { ($0.title, $0.timing.kind) })")
    }
    await control("schedule.close", "press")
    FileHandle.standardError.write(Data("PASS SwiftUI schedule sheet creates six timing kinds, rejects invalid timing, edits without moving and confirms cancellation.\n".utf8))
  }
}
