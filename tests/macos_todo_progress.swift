import CDesktop
import Foundation

@main struct NativeTodoProgressCheck {
    static func main() throws {
        let args = ProcessInfo.processInfo.arguments
        precondition(args.count == 4)
        func read<T: Decodable>(_ fields: [String: Any], as type: T.Type) throws -> T {
            let data = try JSONSerialization.data(withJSONObject: fields)
            let raw = String(decoding:data,as:UTF8.self)
            guard let result = dc_read_view(args[1],raw) else { fatalError("No native data") }
            defer { dc_free(result) }
            let reply = try JSONDecoder().decode(WorkspaceReply<T>.self,from:Data(String(cString:result).utf8))
            guard reply.ok, let value = reply.data else { fatalError(reply.error ?? "No native projection") }
            return value
        }
        let history = try read(["op":"chat.progress.history","chat":args[2]],as:TodoHistorySheet.Page.self)
        precondition(history.items.first?.kind == "turnStart")
        precondition(history.items.last?.snapshot.todos.first?.content == "Inspect fixture")
        precondition(history.items[1].proposalSequence != nil)
        let cleared = try read(["op":"chat.progress.history","chat":"clear","limit":2],as:TodoHistorySheet.Page.self)
        precondition(cleared.items.map(\.title) == ["重新提交同一进度", "已清空任务清单"],
                     "Unexpected empty-list history labels: \(cleared.items.map(\.title))")
        precondition(cleared.items.allSatisfy { $0.snapshot.todos.isEmpty && $0.proposalSequence != nil })
        guard let cursor = cleared.nextBefore else { fatalError("Missing older history cursor") }
        let older = try read(["op":"chat.progress.history","chat":"clear","before":cursor],
                             as: TodoHistorySheet.Page.self)
        precondition(older.items.map(\.title) == ["进度更新"])
        precondition(older.items.first?.snapshot.todos.first?.status == "in_progress")
        precondition(older.nextBefore == nil)
        precondition(history.items.first?.title == "新回合清除进度")
        print("PASS native Todo history labels distinguish explicit clear, duplicate empty snapshot and new turn after reopen")
        let projects = try read(["op":"agents.progress","project":args[3]],as:ProjectAgentProgressSheet.Page.self)
        precondition(projects.items.map(\.jobState) == ["queued","cancelled","failed"])
        precondition(projects.items.last?.stateText == "失败")
        precondition(projects.items[1].counts.completed == 0)
        print("PASS SwiftUI progress DTOs use the real native read view, with exact history and project outcome labels")
    }
}
