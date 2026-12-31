import AppKit
import CDesktop
@testable import Dunlin_Copilot

extension Trial {
    func turn(_ input: Fields) throws -> Fields {
        let s = store
        let app = NSApplication.shared
        if app.activationPolicy() != .prohibited { _ = app.setActivationPolicy(.prohibited) }
        guard app.activationPolicy() == .prohibited, !app.isActive, s.profiles.count == 1,
              let profile = s.profiles.first, let url = URL(string:profile.endpoint),
              url.host == "127.0.0.1", url.port == input["port"] as? Int,
              profile.authentication == "none", profile.model == "fixture",
              let action = input["action"] as? String else { throw Refused("local model") }
        func state() -> Fields {
            ["busy":s.busy, "running":s.isChatRunning(chat), "active":s.selectedChat?.active == true,
             "hasError": !s.error.isEmpty, "messages":s.messages.compactMap(\.sequence),
             "retry":s.turnOutcomes.map(s.canRetryTurn), "resume":s.turnOutcomes.map(s.canResumeInterruptedTurn),
             "status":s.turnOutcomes.map(\.status), "review":s.turnOutcomes.map(\.needsReview),
             "selection":s.reincludeSelections[chat] != nil]
        }
        if action == "stop" { s.stopSelectedChat() }
        else if action != "finish" {
            s.selectChat(from: nil, to: chat)
            try wait("messages") { !s.messagesLoading }
            pump(0.16)
            s.turnOutcomesError = "in flight"
            s.loadTurnOutcomes(chat:chat)
            try wait("outcomes") { s.turnOutcomesError != "in flight" }
            guard s.turnOutcomesError == nil else { throw Refused("missing outcomes") }
            if action == "check" { return state() }
            // 模型仅由本地夹具返回固定文字或断开，绝不给授权面板发送批准事件。
            if action == "start" {
                guard s.messages.isEmpty && !s.hasChatRuns else { throw Refused("not empty") }
                s.run(input:"private-message")
                return state()
            }
            if action == "quote" {
                guard let record = input["record"] as? Int64, let keys = input["keys"] as? [String],
                      record > 0, !keys.isEmpty, keys.count <= 32 else { throw Refused("selection") }
                s.reincludeSelections[chat] = ContextSourceSelection(record:record,digests:keys.sorted())
                s.run(input:"include selected")
            } else if action == "next" {
                guard s.reincludeSelections[chat] == nil else { throw Refused("retained selection") }
                s.run(input:"without selection")
            } else {
                guard let card = s.turnOutcomes.last, let run = input["run"] as? String else { throw Refused("card") }
                if action == "resume" && card.resumeRun == run {
                    s.resumeInterruptedTurn(card)
                } else if action == "retry" && card.retryRun == run {
                    s.retryTurn(card)
                } else if action == "blocked" {
                    s.retryTurn(card)
                    s.resumeInterruptedTurn(card)
                    pump(0.2)
                    return state()
                } else { throw Refused("wrong operation") }
            }
            pump(0.3)
        }
        try wait("stop") { !s.isChatRunning(chat) && !s.messagesLoading }
        pump(0.22)
        guard !app.isActive, !app.windows.contains(where: { $0.isVisible && !($0 is NSPanel) }) else {
            throw Refused("visible")
        }
        return state()
    }
}
