import Combine
import AppKit
import SwiftUI

private var companionTitles: [String: String] { [
  "dsh-pet-live2d": appText("plugin_workbench.live_look_princess_5db8d1620"),
  "dsh-pet": appText("plugin_workbench.blue_big_fat_fish_5078edeb2"),
  "dsh-pet-sayaka": appText("plugin_workbench.sae_heung_trees_8274dbf80"),
  "dsh-pet-dafeiyu": appText("plugin_workbench.faery_table_pet_f64ed439c")
] }

struct ChatCompanions: View {
  @EnvironmentObject var store: WorkspaceStore
  let chat: String
  var openRequest: UUID? = nil
  @State private var selection: String?
  @State private var showing = false

  var body: some View {
    let clients = store.pluginClients.filter { ($0.slots?.contains("shell.overlay") ?? false) || companionTitles[$0.package] != nil }
    if let first = clients.first {
      Button { showing.toggle() } label: { Label(appText("plugin_workbench.table_pet_6ccce1536"), systemImage: "pawprint") }
        .accessibilityIdentifier("chat.companions")
        .onChange(of: openRequest) { _, request in if request != nil { showing = true } }
        .workspacePopover(isPresented: $showing) {
          let client = clients.first { $0.ownerID == selection } ?? first
          VStack(spacing: 0) {
            HStack {
              Picker(appText("plugin_workbench.table_pet_6ccce1536"), selection: Binding(get: { client.ownerID }, set: { selection = $0 })) {
                ForEach(clients) { pet in Text(pluginWorkbenchTitle(pet.package)).tag(pet.ownerID) }
              }
              Spacer()
              Button(appText("plugin_workbench.desktop_floating_9b19bc5aa")) {
                showing = false
                store.companionPanel.show(store: store, client: client, chat: chat)
              }.accessibilityIdentifier("companion.float")
              Button(appText("common.done")) { showing = false }
            }.padding(12)
            Divider()
            CompanionSurface(client: client, chat: chat).id(client.ownerID + chat)
          }.frame(width: 440, height: 380)
        }
    }
  }
}

private struct CompanionSurface: View {
  @EnvironmentObject var store: WorkspaceStore
  let client: PluginClient
  let chat: String
  var body: some View {
    PluginClientSurface(client: client, chat: chat, onFault: { diagnostic in
              store.extensionRequest(client.owner.merging(["op":"extensions.clientFault","diagnostic":diagnostic]) { _, new in new }, as: [ExtensionRow].self) { _ in
                store.refreshPluginPages()
                store.pollExtensionHealth()
              }
            }, storageIdentity: store.directory.path, slot: "shell.overlay", onRequest: { command, args, reply in
              store.pluginClientRequest(client, chat: chat, command: command, args: args, reply: reply)
            })
  }
}

// An overlay plug-in receives pointer coordinates relative to its viewport.
// Hand dragging over to the system so the same gesture continues across
// displays without requiring plug-in-specific geometry.
@MainActor private final class CompanionWindow: NSPanel {
  private var press: NSEvent?
  private var releaseObserver: Timer?
  private var dragReleaseEvent: NSEvent?
  private var awaitingNextPress = false

  private func finishDrag(_ event: NSEvent) {
    releaseObserver?.invalidate()
    releaseObserver = nil
    dragReleaseEvent = nil
    awaitingNextPress = true
    let pointer = NSEvent.mouseLocation
    let localRelease = convertPoint(fromScreen: pointer)
    // Leave a reachable grab point at the exposed outer edges. At a shared
    // edge the same position is reachable from the adjoining screen.
    if let screen = NSScreen.screens.first(where: { $0.frame.contains(pointer) }) {
      let f = screen.frame, safe = screen.visibleFrame.insetBy(dx: 48, dy: 48)
      func exposed(_ x: CGFloat, _ y: CGFloat) -> Bool {
        !NSScreen.screens.contains { $0 !== screen && $0.frame.contains(NSPoint(x: x, y: y)) }
      }
      var offset = NSPoint.zero
      if pointer.x < safe.minX && exposed(f.minX-1, pointer.y) { offset.x = max(safe.minX-pointer.x, screen.visibleFrame.minX-frame.minX) }
      if pointer.x > safe.maxX && exposed(f.maxX+1, pointer.y) { offset.x = min(safe.maxX-pointer.x, screen.visibleFrame.maxX-frame.maxX) }
      if pointer.y < safe.minY && exposed(pointer.x, f.minY-1) { offset.y = max(safe.minY-pointer.y, screen.visibleFrame.minY-frame.minY) }
      if pointer.y > safe.maxY && exposed(pointer.x, f.maxY+1) { offset.y = min(safe.maxY-pointer.y, screen.visibleFrame.maxY-frame.maxY) }
      if offset != .zero { setFrameOrigin(NSPoint(x: frame.minX+offset.x, y: frame.minY+offset.y)) }
    }
    if let up = NSEvent.mouseEvent(with: .leftMouseUp, location: localRelease,
                                   modifierFlags: event.modifierFlags, timestamp: ProcessInfo.processInfo.systemUptime,
                                   windowNumber: windowNumber, context: nil, eventNumber: event.eventNumber,
                                   clickCount: event.clickCount, pressure: 0) {
      super.sendEvent(up)
    }
  }

  override func sendEvent(_ event: NSEvent) {
    switch event.type {
    case .leftMouseDown:
      awaitingNextPress = false
      press = contentLayoutRect.insetBy(dx: 6, dy: 6).contains(event.locationInWindow) ? event : nil
    case .leftMouseDragged:
      if releaseObserver != nil { return }
      guard let down = press else { break }
      let start = down.locationInWindow, point = event.locationInWindow
      guard hypot(point.x-start.x, point.y-start.y) >= 5 else { break }
      press = nil
      super.sendEvent(event)
      dragReleaseEvent = down
      // WindowServer expects the original down. Its drag session is asynchronous
      // and may consume the up; settle WebKit's capture exactly once.
      let timer = Timer(timeInterval: 1.0/60, repeats: true) { [weak self] timer in
        MainActor.assumeIsolated {
          guard let self else { timer.invalidate(); return }
          if NSEvent.pressedMouseButtons & 1 == 0, let release = self.dragReleaseEvent { self.finishDrag(release) }
        }
      }
      releaseObserver = timer
      RunLoop.main.add(timer, forMode: .common)
      performDrag(with: down)
      return
    case .leftMouseUp:
      if releaseObserver != nil { finishDrag(event); return }
      if awaitingNextPress { return }
      press = nil
    default: break
    }
    super.sendEvent(event)
  }

  override func close() {
    releaseObserver?.invalidate()
    releaseObserver = nil
    press = nil
    super.close()
  }

}

@MainActor final class CompanionPanel: NSObject, NSWindowDelegate {
  private var window: NSPanel?
  private var ownerChanges: AnyCancellable?

  func show(store: WorkspaceStore, client: PluginClient, chat: String) {
    window?.close()
    let screen = NSApp.keyWindow?.screen ?? NSScreen.main
    let available = screen?.visibleFrame.size ?? NSSize(width: 1000, height: 760)
    let size = NSSize(width: min(available.width, max(440, available.width * 0.48)),
                      height: min(available.height, max(350, available.height * 0.60)))
    let panel = CompanionWindow(contentRect: NSRect(origin: .zero, size: size),
                        styleMask: [.titled, .closable, .utilityWindow, .resizable],
                        backing: .buffered, defer: false)
    panel.title = pluginWorkbenchTitle(client.package)
    panel.titlebarAppearsTransparent = true
    panel.backgroundColor = .clear
    panel.isOpaque = false
    panel.hasShadow = false
    panel.isReleasedWhenClosed = false
    panel.isFloatingPanel = true
    panel.level = .floating
    panel.hidesOnDeactivate = false
    panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary]
    panel.contentView = NSHostingView(rootView: CompanionSurface(client: client, chat: chat).environmentObject(store))
    panel.delegate = self
    window = panel
    let epoch = store.identityEpoch
    ownerChanges = store.$pluginClients.sink { [weak store, weak panel] clients in
      if store?.identityEpoch != epoch || !clients.contains(where: { $0.ownerID == client.ownerID }) { panel?.close() }
    }
    guard window === panel else { return }
    panel.center()
    panel.makeKeyAndOrderFront(nil)
  }

  func windowWillClose(_ notification: Notification) {
    guard let panel = notification.object as? NSPanel, window === panel else { return }
    ownerChanges?.cancel()
    ownerChanges = nil
    panel.contentView = nil
    window = nil
  }
}

func pluginWorkbenchTitle(_ package:String)->String {
  if let title = companionTitles[package] { return title }
  switch package {case "dsh-better-sidebar":return appText("plugin_workbench.file_sidebar_5dcc0d8d4");case "dsh-project-manager":return appText("plugin_workbench.project_board_a82e3d856");case "dsh-image-gen":return appText("plugin_workbench.image_workstation_7ae0b38f5");case "dshmarket":return appText("plugin_workbench.dsh_market_baea13773");case "dsh-checkpoint-rewind":return appText("plugin_workbench.checkpoints_199a0dbda");default:return package}
}
// 只有共享服务核对过的声明才能进入菜单。实例、配置和参数发生变化时需要重新选择。
struct PluginWorkbenchMenu: Decodable {
  struct Item: Decodable, Identifiable {
    struct Parameter: Decodable {
      let name: String
      let type: String?
      let required: Bool
    }
    let command, arguments, declarationHash: String
    let parameters: [Parameter]?
    var id: String { command }
    var title: String {
      if command.hasPrefix("slash:") { return "/" + command.dropFirst(6) }
      if command.hasPrefix("tool:") { return appText("plugin_workbench.tools_f4c479395") + command.dropFirst(5) }
      return command
    }
    var guidance: String {
      if arguments == "empty" { return appText("plugin_workbench.command_only_accepts_empty_b0a392641") }
      let fields = (parameters ?? []).map {
        $0.name + ($0.type.map { " (\($0))" } ?? "") + ($0.required ? appText("plugin_workbench.shall_fill_c36e90edc") : "")
      }
      return fields.joined(separator: "，")
    }
  }
  let configurationHash: String
  let commands: [Item]

  func selection(_ item: Item, client: PluginClient, epoch: Int64, chat: String?) -> ExtensionCommandSelection {
    ExtensionCommandSelection(source:client.source,package:client.package,command:item.command,title:item.title,
      version:client.version,instance:client.instance,
      workbench:.init(owner:client.ownerID,digest:client.digest,epoch:epoch,chat:chat,
                      configurationHash:configurationHash,item:item))
  }
}

struct PluginPageSummary: Decodable {
  struct Storage: Decodable {
    let managedStorage, browserStorage: Bool
    let items, bytes: Int
    let hash, scope: String
  }
  struct Presentation: Decodable {
    struct Glass: Decodable {
      let enabled: Bool
      let mode: String
      let blur, frost, brightness: Double
    }
    let published: Bool
    let glow: Bool?
    let glass: Glass?
    let hash: String?
    let selectedBytes, globalBytes: Int?
  }
  let storage: Storage
  let presentation: Presentation
}

private struct PluginPageDetails: View {
  let value: PluginPageSummary
  var body: some View {
    let storage = value.storage, style = value.presentation
    VStack(alignment:.leading,spacing:10) {
      Text(appText("plugin_workbench.page_storage_bd8d0c80c")).font(.headline)
      if storage.managedStorage {
        Text(appText("plugin_workbench.trusted_storage_items_bytes_b99b46006", "\(storage.items)", "\(storage.bytes)"))
        Text(storage.scope == "schema" ? appText("plugin_workbench.segregate_data_structure_versi_a3b2bf731") : appText("plugin_workbench.segregate_summary_7144de6d9"))
        Text(storage.hash).font(.caption.monospaced()).textSelection(.enabled)
      }
      if storage.browserStorage { Text(appText("plugin_workbench.workstations_floating_layer_br_9fc03b43e")) }
      Divider()
      Text(appText("plugin_workbench.show_settings_7ce72c08f")).font(.headline)
      if style.published, let glass=style.glass, let glow=style.glow, let hash=style.hash {
        Text(appText("plugin_workbench.optimus_glass_c1fbc4b34", "\(glow ? appText("plugin_workbench.text_39eae64cf") : appText("plugin_workbench.text_5d0ae622f"))", "\(glass.enabled ? appText("plugin_workbench.text_39eae64cf") : appText("plugin_workbench.text_5d0ae622f"))", "\(glass.mode)"))
        Text(appText("plugin_workbench.blur_sand_brightness_dfbafda77", "\(glass.blur.formatted())", "\(glass.frost.formatted())", "\(glass.brightness.formatted())"))
        Text(appText("plugin_workbench.selected_style_bytes_global_st_a631c0175", "\(style.selectedBytes ?? 0)", "\(style.globalBytes ?? 0)"))
        Text(hash).font(.caption.monospaced()).textSelection(.enabled)
      } else { Text(appText("plugin_workbench.version_yet_f9419175b")) }
    }.font(.callout).padding(18).frame(width:350,alignment:.leading)
  }
}

struct PluginWorkbenchView:View {
  @EnvironmentObject var store:WorkspaceStore
  @Environment(\.colorScheme) private var colorScheme
  let client:PluginClient
  @State private var menu:PluginWorkbenchMenu?
  @State private var summary:PluginPageSummary?
  @State private var showingSummary=false
  @State private var menuFailed=false
  @State private var commandsOwner=""
  @State private var selectedCommand:ExtensionCommandSelection?
  var body:some View {
    let chat=store.selected ?? store.chats.first(where:{!$0.archived})?.id
    VStack(alignment:.leading,spacing:0){
      HStack {
        Text(pluginWorkbenchTitle(client.package)).font(.title2.bold())
        Spacer()
        if let menu, commandsOwner == client.ownerID, !menu.commands.isEmpty {
          Menu(appText("plugin_workbench.command_928f87d45")) {
            ForEach(menu.commands) { item in
              Button(item.title) {
                selectedCommand = menu.selection(item,client:client,epoch:store.identityEpoch,chat:chat)
              }.disabled(item.arguments == "slash" && chat == nil)
            }
          }.fixedSize().accessibilityIdentifier("plugin.commands")
        }
        if menuFailed { Text(appText("plugin_workbench.command_available_192cf17c9")).font(.caption).foregroundStyle(.secondary) }
        Button { refreshMenu() } label: { Image(systemName:"arrow.clockwise") }
          .help(appText("plugin_workbench.refresh_public_commands_d448afd79")).accessibilityLabel(appText("plugin_workbench.refresh_public_commands_d448afd79"))
        Button(appText("plugin_workbench.page_status_a0e35b3f1")) { refreshSummary() }
          .accessibilityIdentifier("plugin.page.summary")
          .workspacePopover(isPresented:$showingSummary) {
            if let summary { PluginPageDetails(value:summary) }
            else { Text(appText("plugin_workbench.page_status_bd0e515ba")).padding() }
          }
        Text(client.version).font(.caption).foregroundStyle(.secondary)
      }.padding(.horizontal,24).padding(.vertical,14)
      Divider()
      PluginClientSurface(client:client,chat:chat ?? "workbench",onFault:{ diagnostic in
        store.extensionRequest(client.owner.merging(["op":"extensions.clientFault","diagnostic":diagnostic]){_,new in new},as:[ExtensionRow].self){_ in store.refreshPluginPages();store.pollExtensionHealth()}
      },storageIdentity:store.directory.path,slot:"dunlin.workbench",theme:(store.themeScheme ?? colorScheme) == .dark ? "dark":"light",themeDefinition:store.pluginThemeDefinition,presentations:store.pluginPresentationValues,onRequest:{command,args,reply in
        store.pluginClientRequest(client,chat:chat,command:command,args:args,reply:reply)
      }).id("\(store.identityEpoch):workbench:\(chat ?? "none"):\(client.ownerID)")
    }.task(id:"\(store.identityEpoch):\(client.ownerID)") {
      selectedCommand=nil;summary=nil;showingSummary=false
      refreshMenu()
    }
      .sheet(item:$selectedCommand,onDismiss:{store.reload();store.reloadProjects();refreshMenu()}) {selection in ExtensionCommandSheet(selection:selection)}
  }
  private func refreshMenu() {
    let owner=client.ownerID
    commandsOwner=owner;menu=nil;menuFailed=false
    store.extensionRequest(client.owner.merging(["op":"extensions.workbenchCommands","digest":client.digest]){_,new in new},
                           as:PluginWorkbenchMenu.self) { response in
      guard owner==commandsOwner,store.pluginClients.contains(where:{$0.ownerID==owner}) else{return}
      menu=response.ok ? response.data:nil
      menuFailed=menu==nil
    }
  }
  private func refreshSummary() {
    let owner=client.ownerID
    store.extensionRequest(client.owner.merging(["op":"extensions.clientSummary","digest":client.digest]){_,new in new},
                           as:PluginPageSummary.self) { response in
      guard owner==commandsOwner,store.pluginClients.contains(where:{$0.ownerID==owner}) else{return}
      summary=response.ok ? response.data:nil
      showingSummary=true
    }
  }
}
extension WorkspaceStore {
  func pluginWorkbenchRequest(_ client:PluginClient,chat:String?,command:String,args:[String:Any],reply:@escaping(Any?,String?)->Void){
    let owner=client.owner
    func request(_ op:String,_ extra:[String:Any]=[:],done:@escaping(WorkspaceReply<JSONValue>)->Void){var body=owner;body["op"]=op;if let chat {body["chat"]=chat};body.merge(extra){_,new in new};extensionRequest(body,as:JSONValue.self,completion:done)}
    func object(_ value:JSONValue?)->Any? {guard let value,let bytes=try? JSONEncoder().encode(value) else{return nil};return try? JSONSerialization.jsonObject(with:bytes,options:.fragmentsAllowed)}
    func finish(_ result:WorkspaceReply<JSONValue>){guard result.ok else {reply(nil,result.error ?? appText("plugin_workbench.plugin_operation_failed_995992736"));return};reply(object(result.data),nil)}
    if command=="native.snapshot" {request("extensions.clientContext",done:finish);return}
    if command=="config.set" {
      guard let field=args["field"] as? String,!field.isEmpty,field.count<=128,!["__proto__","constructor","prototype"].contains(field),let value=args["value"] else{reply(nil,appText("plugin_workbench.invalid_settings_field_ca4b4af9a"));return}
      request("extensions.config.get"){loaded in
        guard loaded.ok,let data=object(loaded.data) as? [String:Any],var config=data["config"] as? [String:Any],let hash=data["hash"] as? String else{reply(nil,appText("extensions.configure_reading_failed_e5ed04984"));return}
        config[field]=value
        request("extensions.settings.apply",["config":config,"expectedHash":hash]){saved in
          guard saved.ok else{reply(nil,saved.error ?? appText("extensions.configure_save_failed_472c5529b"));return};if (object(saved.data) as? [String:Any])?["rebound"] as? Bool == true {self.refreshPluginPages()};reply(config,nil)
        }
      };return
    }
    // UI-only actions also validate the current active owner/version in C.
    request("extensions.clientContext"){validated in
      guard validated.ok,let snapshot=object(validated.data) as? [String:Any] else{reply(nil,validated.error ?? appText("plugin_workbench.plugin_disabled_64781d85b"));return}
      if command=="native.clipboard.write" {
        guard let text=args["text"] as? String,text.utf8.count<=65_536,!text.contains("\0") else{reply(nil,appText("plugin_workbench.duplicate_content_beyond_limit_bc59b9cfe"));return}
        NSPasteboard.general.clearContents();guard NSPasteboard.general.setString(text,forType:.string) else{reply(nil,appText("plugin_workbench.could_write_clipboard_61957ce5d"));return};reply(["copied":true],nil);return
      }
      if command=="native.directory.pick" {let panel=NSOpenPanel();panel.canChooseFiles=false;panel.canChooseDirectories=true;panel.allowsMultipleSelection=false;reply(panel.runModal() == .OK ? panel.url?.path:NSNull(),nil);return}
      if command=="native.session.open" {
        guard let id=args["id"] as? String,let sessions=snapshot["sessions"] as? [String:Any],let byId=sessions["byId"] as? [String:Any],byId[id] != nil else{reply(nil,appText("plugin_workbench.chat_does_exist_2d98325ea"));return}
        if let selected=self.selected {self.persistDraft(selected)};self.selected=id;self.route="chat";reply(["value":true,"snapshot":snapshot],nil);return
      }
      if command=="native.plugin.open" {let name=args["name"] as? String ?? "";if let page=self.pluginPages.first(where:{$0.package==name}){self.pluginPageID=page.id;self.route="plugin"};reply(["value":true,"snapshot":snapshot],nil);return}
      var method=String(command.dropFirst("native.".count)),arguments=args
      if command=="native.remoteSession" {
        let remoteMethod=args["method"] as? String ?? "",values=args["args"] as? [Any] ?? []
        if remoteMethod=="canOpenWorkspacePath" {reply(["ok":true,"value":true],nil);return}
        if remoteMethod=="list" {reply(["ok":true,"value":snapshot["sessions"] ?? [:]],nil);return}
        if remoteMethod=="openWorkspacePath",let input=values.first as? [String:Any],let path=input["path"] as? String {
          let url=URL(fileURLWithPath:path);if input["action"] as? String == "reveal" {NSWorkspace.shared.activateFileViewerSelecting([url]);reply(["ok":true,"value":true],nil)}else{reply(["ok":NSWorkspace.shared.open(url)],nil)};return
        }
        method="session."+remoteMethod;arguments=values.first as? [String:Any] ?? [:]
      }
      if method=="workspace.create" {
        // 即使页面给出了目录也让用户亲自选择，不把页面字符串当作目录授权。
        let panel=NSOpenPanel(),epoch=self.identityEpoch
        panel.message=appText("plugin_workbench.creates_item_select_bff964430", "\(client.package)")
        panel.canChooseFiles=false;panel.canChooseDirectories=true;panel.allowsMultipleSelection=false
        guard panel.runModal() == .OK,let path=panel.url?.path,epoch==self.identityEpoch,
              self.pluginClients.contains(where:{$0.ownerID==client.ownerID}) else {
          reply(nil,appText("plugin_workbench.unselected_folders_plugins_cha_af719d451"));return
        }
        arguments.removeValue(forKey:"path");arguments["cwd"]=path
      }
      request("extensions.clientAction",["method":method,"arguments":arguments]){result in
        if result.ok {self.reload();self.reloadProjects();if method=="session.prompt" {self.startNativePluginJobs()}};finish(result)
      }
    }
  }
}
