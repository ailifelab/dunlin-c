import AppKit
import CDesktop
import Foundation

@main struct NativeLiveMailCheck {
    @MainActor static func main() async throws {
        let app=NSApplication.shared
        app.setActivationPolicy(.accessory)
        app.finishLaunching()
        let store=WorkspaceStore()
        let root=URL(fileURLWithPath:CommandLine.arguments[1])
        func waitFor(_ label:String, _ ready:()->Bool) async {
            for _ in 0..<240 {
                if ready(){return}
                try? await Task.sleep(for:.milliseconds(80))
            }
            fatalError("Timed out: \(label) · \(store.error)")
        }
        await waitFor("startup"){
            store.configurationReady && !store.creatingChat && !store.busy && !store.switchingModel &&
                !store.workspaceTransitioning && !store.attachmentInteraction && store.chats.contains{$0.id=="recipient"}
        }
        let old=store.selected
        precondition(store.openChat("recipient"))
        store.selectChat(from:old,to:"recipient")
        await waitFor("recipient model"){store.profileID=="fixture" && store.attachmentsLoaded && !store.busy}
        let autoInbox = ProcessInfo.processInfo.environment["DUNLIN_TEST_AUTO_INBOX"] == "1"
        precondition(store.knowledgePreferences.rag ==
            (ProcessInfo.processInfo.environment["DUNLIN_TEST_INBOX_KNOWLEDGE"] == "1"))
        precondition(!store.generalPreferences.projectInboxAutoTurn)
        if autoInbox {
            store.generalPreferences.projectInboxAutoTurn = true
            store.saveSettings()
        }
        store.run(input:"native-macos-live-mail")
        await waitFor("held model request"){FileManager.default.fileExists(atPath:root.appendingPathComponent("started").path)}
        precondition(store.busy)
        let context:[String:Any]=["project":"project","sender":"sender","receiver":"recipient"]
        struct Receipt:Decodable {let sequence:Int64;let state:String}
        func mail(_ fields:[String:Any]) async -> Receipt {
            await withCheckedContinuation { continuation in
                store.workspaceRequest(context.merging(fields){_,new in new},as:Receipt.self,mailbox:true) { result in
                    guard result.ok,let value=result.data else {fatalError("Mailbox request failed: \(result.error ?? "")")}
                    continuation.resume(returning:value)
                }
            }
        }
        let queued=await mail(["op":"agents.send","id":"native-live","target":"next-step","text":"MACOS_MAIL_ORIGINAL"])
        let changed=await mail(["op":"agents.editMessage","id":queued.sequence,
            "payloadSha256":CommandLine.arguments[2],"text":"MACOS_MAIL_REVISED"])
        precondition(changed.state=="pending" && store.busy)
        let queuedTurn = await mail(["op":"agents.send", "id":"native-auto", "target":"next-turn", "text":"MACOS_AUTO_TURN"])
        precondition(queuedTurn.state=="pending")
        if autoInbox {
            let pending = await mail(["op":"agents.send", "id":"native-later", "target":"next-turn", "text":"MACOS_LATER_TURN"])
            precondition(pending.state=="pending")
        }
        try Data().write(to:root.appendingPathComponent("release"))
        await waitFor("paired model result"){!store.busy && store.messages.contains{$0.content=="MACOS_LIVE_MAIL_RECEIVED"}}
        if autoInbox {
            precondition(store.messages.contains{$0.content=="MACOS_AUTO_TURN_DONE"})
            precondition(store.messages.contains{$0.content=="MACOS_LATER_TURN_DONE"})
            print("PASS WorkspaceStore preference drains two queued turns and retains the first reply")
        } else {
            precondition(!store.messages.contains{$0.content=="MACOS_AUTO_TURN_DONE"})
        }
        print("PASS native macOS WorkspaceStore sends and edits while its model queue waits")
        let wakes=CommandLine.arguments[3...4]
        store.startNativePluginJobs()
        await waitFor("native family wakes"){
            !store.busy && wakes.allSatisfy{wake in store.agentJobs.contains{$0.id==wake && $0.state=="succeeded"}}
        }
        precondition(store.agentJobs.contains{$0.id=="native-manual" && $0.state=="queued"})
        print("PASS native macOS WorkspaceStore cold wakes the original parent and child and leaves the manual queue alone")
        if ProcessInfo.processInfo.environment["DUNLIN_TEST_PROJECT_CONTINUATION"] == "1" {
            guard let original = store.agentJobs.first(where:{$0.id=="seed-child" && $0.canContinue}) else {
                fatalError("Missing settled original child")
            }
            store.continueAgent(original,task:"macos-project-continuation")
            await waitFor("settled child continuation queued") {
                store.agentJobs.contains{$0.task=="macos-project-continuation" && $0.state=="queued"}
            }
            let next=store.agentJobs.first{$0.task=="macos-project-continuation"}!
            precondition(next.chat==original.chat && next.parent==original.parent && next.model==original.model)
            store.runAgent(next)
            await waitFor("settled child continuation result"){
                !store.busy && store.agentJobs.contains{$0.id==next.id && $0.state=="succeeded"}
            }
            print("PASS macOS WorkspaceStore continues a settled child in the same chat and lineage")
        }
        await waitFor("native automatic report"){
            !store.busy && store.agentJobs.contains{
                $0.chat=="agent-seed-parent" && $0.id.hasPrefix("mail-wake-") && $0.state=="succeeded"
            }
        }
        print("PASS native macOS WorkspaceStore delivers one automatic settlement to the original parent")
        let childID="native-interrupt-child"
        guard let queuedChild=store.agentJobs.first(where:{$0.id==childID && $0.state=="queued"}) else {
            fatalError("Missing queued interrupt fixture")
        }
        store.runAgent(queuedChild)
        await waitFor("held child and current generation"){
            FileManager.default.fileExists(atPath:root.appendingPathComponent("interrupt-started").path)
            && store.agentJobs.contains{$0.id==childID && $0.canInterrupt}
        }
        guard let activeChild=store.agentJobs.first(where:{$0.id==childID && $0.canInterrupt}) else {
            fatalError("Missing active interrupt fixture")
        }
        store.interruptAgent(activeChild)
        await waitFor("directed child interruption"){
            !store.busy && store.agentJobs.contains{$0.id==childID && $0.state=="cancelled"}
        }
        precondition(!FileManager.default.fileExists(atPath:root.appendingPathComponent("interrupt-replied").path))
        precondition(store.agentJobs.contains{$0.id=="native-interrupt-grand" && $0.state=="queued"})
        precondition(store.agentJobs.contains{$0.id=="native-interrupt-parent" && $0.state=="succeeded"})
        print("PASS native macOS WorkspaceStore interrupts only the selected child before the model replies")
        store.newChat(modelOverride:"fixture")
        await waitFor("ordinary source"){!store.creatingChat && !store.busy && store.selectedChat?.project == ""}
        guard let source=store.selected else {fatalError("Missing ordinary source")}
        store.run(input:"native ordinary seed")
        await waitFor("ordinary source completed"){
            !store.busy && store.messages.contains{$0.content=="MACOS_ORDINARY_SEED"}
        }
        store.createAgent(project:"",model:"fixture",task:"native ordinary branch",forkChat:source)
        await waitFor("ordinary branch queued"){store.agentJobs.contains{$0.ordinary == true && $0.forkSource == source}}
        guard let branch=store.agentJobs.first(where:{$0.ordinary == true && $0.forkSource == source && $0.state=="queued"}) else {
            fatalError("Missing queued ordinary branch")
        }
        store.runAgent(branch)
        await waitFor("ordinary branch completed"){!store.busy && store.agentJobs.contains{$0.id==branch.id && $0.state=="succeeded"}}
        print("PASS native macOS WorkspaceStore creates and runs an ordinary chat fork")
        func tree(_ parent:String, before:Int64=0, limit:Int=30) async -> AgentTreePage {
            await withCheckedContinuation { continuation in
                store.readLocalView(["op":"agents.tree","project":"project","parent":parent,
                                     "before":before,"limit":limit],as:AgentTreePage.self) { response in
                    guard response.ok,let page=response.data else {fatalError("Failed native tree page")}
                    continuation.resume(returning:page)
                }
            }
        }
        let first=await tree("",limit:1)
        guard let cursor=first.next,let newest=first.rows.first else {fatalError("Missing root page")}
        let second=await tree("",before:cursor,limit:1)
        precondition(second.rows.count==1 && second.rows[0].sequence < newest.sequence)
        let children=await tree("native-interrupt-parent")
        precondition(children.rows.count==1 && children.rows[0].id==childID && children.rows[0].hasChildren == true)
        let descendants=await tree(childID)
        precondition(descendants.rows.count==1 && descendants.rows[0].id=="native-interrupt-grand")
        store.createAgent(project:"project",model:"fixture",task:"native tree fork",
                          parent:"seed-parent",forkChat:"agent-seed-parent")
        await waitFor("selected native tree fork"){store.agentJobs.contains{$0.task=="native tree fork"}}
        let forks=await tree("seed-parent")
        guard let newFork=forks.rows.first(where:{$0.task=="native tree fork"}),
              let forkSource=newFork.forkSource else{fatalError("Missing native tree source")}
        precondition(forkSource=="agent-seed-parent" && store.openChat(forkSource))
        precondition(store.selected==forkSource)
        print("PASS macOS native read view decodes scoped project roots and child levels with stable paging")
        exit(0)
    }
}
