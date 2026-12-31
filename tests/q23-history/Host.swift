import AppKit
import SwiftUI
import CDesktop
@testable import Dunlin_Copilot

typealias Fields = [String: Any]
struct Refused: Error { let reason: String; init(_ s: String) { reason = s } }

// 只序列化隔离夹具里的返回值，测试用脚本单独核对可公开字段，不导出整个对象到报告。
func object(_ value: Any) -> Any {
    if let json = value as? JSONValue {
        return try! JSONSerialization.jsonObject(with: JSONEncoder().encode(json), options: .fragmentsAllowed)
    }
    if value is String || value is NSNumber || value is NSNull { return value }
    let mirror = Mirror(reflecting: value)
    if mirror.displayStyle == .optional { return mirror.children.first.map { object($0.value) } ?? NSNull() }
    if mirror.displayStyle == .collection { return mirror.children.map { object($0.value) } }
    var result = Fields()
    for field in mirror.children {
        if let label = field.label { result[label] = object(field.value) }
    }
    return result
}

@MainActor
final class Trial {
    let store: WorkspaceStore
    let chat: String
    var window: NSWindow?
    init() throws {
        let args = CommandLine.arguments
        guard args.count == 5, args[1] == "--data-dir" else { throw Refused("arguments") }
        let folder = URL(fileURLWithPath: args[3], isDirectory: true)
        let tmp = URL(fileURLWithPath: ProcessInfo.processInfo.environment["QWORK"]! + "/tmp", isDirectory: true)
        guard folder.resolvingSymlinksInPath().path.hasPrefix(tmp.resolvingSymlinksInPath().path + "/"),
              folder.lastPathComponent == "data", args[2] == folder.deletingLastPathComponent().path + "/boot",
              FileManager.default.fileExists(atPath: args[2] + "/guest.locked") else { throw Refused("fixture") }
        chat = args[4]
        // 空的启动目录只阻止自动启动后台宿主。测试数据目录另开真实身份、租约和服务。
        store = WorkspaceStore()
        guard store.handle == nil, store.guestLocked,
              let catalog = dc_identity_open(folder.path) else { throw Refused("catalog") }
        store.identityCatalog = NativeIdentityReference(raw: catalog)
        guard let identities = store.decode(dc_identity_request(catalog, "{\"op\":\"list\"}"),
                    as: WorkspaceReply<[DesktopIdentity]>.self)?.data,
              let local = identities.first(where: { $0.selected }), local.id == "local",
              local.directory == folder.path, let raw = dc_open(local.directory) else { throw Refused("identity") }
        let handle = NativeStoreReference(raw: raw)
        guard dc_bind_identity(raw, local.id) != 0, dc_identity_access_error(raw, local.id) == nil,
              let rows = store.decode(dc_chats(raw), as: [Chat].self), rows.contains(where: { $0.id == chat })
        else { throw Refused("bound") }
        store.directory = folder
        store.identities = identities
        store.identityEpoch = local.epoch
        store.handle = handle
        store.guestLocked = false
        store.chats = rows
        store.chatCatalogLoaded = true
        store.selected = chat
        store.profileID = store.selectedChat!.model
        if let registry = store.loadConfiguration(handle) { store.acceptConfiguration(registry) }
        guard store.profiles.allSatisfy({ $0.endpoint.hasPrefix("http://127.0.0.1:") && $0.authentication == "none" })
        else { throw Refused("profile") }
    }
    func pump(_ delay: TimeInterval) {
        let end = Date().addingTimeInterval(delay)
        repeat { _ = RunLoop.main.run(mode: .default, before: min(end, Date().addingTimeInterval(0.01))) }
        while Date() < end
    }
    func wait(_ description: String, _ condition: () -> Bool) throws {
        let until = Date().addingTimeInterval(12)
        while !condition() {
            if Date() >= until { throw Refused(description) }
            pump(0.02)
        }
    }
    func fetch<T: Decodable>(_ input: Fields, _ type: T.Type, read: Bool = false) throws -> (T?, Fields) {
        var reply: WorkspaceReply<T>?
        if read { store.readLocalView(input, as: T.self) { reply = $0 } }
        else { store.workspaceRequest(input, as: T.self) { reply = $0 } }
        try wait("reply") { reply != nil }
        let r = reply!
        return (r.data, ["ok": r.ok, "error": r.error ?? "", "data": object(r.data as Any)])
    }

    func operate(_ input: Fields) throws -> Fields {
        let s = store
        switch input["op"] as? String {
        case "tools.list", "tools.locate":
            return try fetch(input, TrajectoryPage<ToolRecord>.self, read: true).1
        case "tools.detail":
            var (row, response) = try fetch(input, ToolRecord.self, read: true)
            if let row {
                response["status"] = row.status
                response["approval"] = row.approvalDecision ?? ""
                response["diagnostic"] = row.diagnostic?.cause ?? ""
            }
            return response
        case "inspect":
            let seq = input["sequence"] as! Int
            s.route = "chat"
            s.inspectTool(sequence: seq)
            let page = s.conversationPage
            s.jumpToToolSource(seq)
            try wait("jump") { s.jumpToMessage == seq }
            return ["page": page, "focus": s.toolFocusSequence ?? -1, "target": s.jumpToMessage ?? -1,
                    "return": s.conversationPage, "sequences": s.messages.compactMap(\.sequence)]
        case "chat.progress.history":
            let (page, response) = try fetch(input, TodoHistorySheet.Page.self, read: true)
            return response.merging(["titles": page?.items.map(\.title) ?? []]) { _, v in v }
        case "progress":
            s.taskProgressChat = nil
            s.loadTaskProgress(chat: chat, through: input["through"] as? Int)
            try wait("progress") { s.taskProgressChat == chat }
            return ["snapshot": object(s.taskProgress as Any), "unfinished": s.taskProgress?.unfinishedAfterReply ?? -1]
        case "outcomes":
            s.turnOutcomesError = "loading"
            s.loadTurnOutcomes(chat: chat, through: input["through"] as? Int)
            try wait("outcomes") { s.turnOutcomesError != "loading" }
            return ["rows": object(s.turnOutcomes), "error": s.turnOutcomesError ?? "",
                    "review": s.turnOutcomes.map(\.needsReview)]
        case "context.records": return try fetch(input, [CompactionRecord].self).1
        case "context.record": return try fetch(input, String.self).1
        case "context.sources", "index.source": return try fetch(input, JSONValue.self).1
        case "openRoles":
            // 从搜索页进入真实聊天读回角色，避免只比对两份同源搜索结果。
            guard let id = input["chat"] as? String, ["origin","other"].contains(id) else { throw Refused("chat") }
            if s.selected == id && s.drafts[id] == nil {
                s.selectChat(from:nil, to:id)
                try wait("draft") { s.drafts[id] != nil }
            }
            guard s.openChat(id,sequence:nil) else { throw Refused("open") }
            try wait("open messages") { !s.messagesLoading && s.drafts[id] != nil }
            guard s.messageReadError == nil, s.selected == id else { throw Refused("selection") }
            return ["chat":id,"roles":s.messages.map(\.role),"sequences":s.messages.compactMap(\.sequence)]
        case "index.status": return try fetch(input, HistoryIndexStatus.self).1
        case "index.pause", "index.quota", "index.rebuild", "index.clear":
            var ok: Bool?
            s.indexOperation(input["op"] as! String, value: input["value"]) { ok = $0 }
            try wait("index operation") { ok != nil }
            return ["ok": ok!, "data": object(s.indexStatus as Any), "warning": s.indexWarning,
                    "rows": s.hits.count]
        case "find":
            s.invalidateHistorySearch()
            s.search = input["query"] as! String
            s.searchProject = input["project"] as? String ?? ""
            s.searchDays = input["days"] as? Int ?? 0
            s.find()
            try wait("find") { s.searchedQuery == s.search }
            return ["hits": object(s.hits), "error": s.searchFailure ?? "", "terms": s.hits.map(\.matchedTerms)]
        case "receiptRows":
            let older = input["older"] as? Bool ?? false
            let previous = s.receiptRows.count
            s.reloadReceipts(older: older)
            try wait("receipts") { s.receiptRows.count > previous || !s.receiptError.isEmpty }
            return ["ids": s.receiptRows.map(\.id), "more": s.receiptMore, "error": s.receiptError]
        case "receipts.detail", "receipts.preview":
            let (item, reply) = try fetch(input, FileReceipt.self, read: input["op"] as? String == "receipts.detail")
            return reply.merging(["status":item?.status ?? ""]) { _, v in v }
        case "receipts.restore": return try fetch(input, FileRestoreResult.self).1
        case "receipts.status", "receipts.cleanup":
            return try fetch(input, FileHistoryStatus.self, read: input["op"] as? String == "receipts.status").1
        case "receipts.pending": return try fetch(input, [PendingFileStage].self, read: true).1
        case "trace.config", "trace.status":
            return try fetch(input, TrajectoryStatus.self, read: input["op"] as? String == "trace.status").1
        case "trace.segments": return try fetch(input, TrajectoryPage<TrajectorySegment>.self, read: true).1
        case "trace.events":
            let (page, reply) = try fetch(input, TrajectoryPage<TrajectoryEvent>.self, read: true)
            return reply.merging(["titles": page?.items.map(\.title) ?? [],
                                   "detail":page?.items.first?.body.formatted ?? ""]) { _, v in v }
        case "trace.export":
            let (data, reply) = try fetch(input, JSONValue.self, read: true)
            return reply.merging(["formatted":data?.formatted ?? ""]) { _, v in v }
        case "trace.clear": return try fetch(input, NoData.self).1
        case "recovery.inspect", "recovery.abandon": return try fetch(input, RecoveryState.self).1
        case "turn": return try turn(input)
        default: return try ui(input)
        }
    }
    func finish() {
        window?.contentView = nil
        window = nil
        store.queue.sync {}
        store.handle = nil
        store.identityCatalog = nil
    }
}

@main struct Host {
    @MainActor static func main() {
        func emit(_ response: Fields) {
            let data = try! JSONSerialization.data(withJSONObject: response, options: [.sortedKeys])
            print("Q23 " + String(decoding: data, as: UTF8.self))
            fflush(stdout)
        }
        do {
            let session = try Trial()
            emit(["ready":session.chat, "identity": session.store.currentIdentity!.id])
            while let line = readLine(), !line.isEmpty {
                let request = try JSONSerialization.jsonObject(with: Data(line.utf8)) as! Fields
                emit(try session.operate(request))
            }
            session.finish()
        } catch {
            emit(["fatal": String(describing:error)])
            exit(1)
        }
    }
}
