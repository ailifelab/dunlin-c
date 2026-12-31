import SwiftUI
struct ContributionAction: Decodable,Identifiable {let id:String;let title:String;let command:String}
struct ContributionSection: Decodable,Identifiable {let id:String;let title:String;let body:String}
struct PluginPage: Identifiable {
  var id:String {contribution.id}
  let source:String,package:String,version:String
  let contribution:NativeContribution
  var workbench=false
}
extension WorkspaceStore {
  func refreshPluginPages() {
    extensionRequest(["op":"extensions.clients"],as:[PluginClient].self) {self.pluginClients=$0.ok ? ($0.data ?? []) : []}
    extensionRequest(["op":"extensions.list"],as:[ExtensionRow].self) {inventory in
      guard inventory.ok,let installed=inventory.data else {self.pluginPages=[];return}
      self.extensionRequest(["op":"extensions.contributions"],as:[NativeContribution].self) {result in
        guard result.ok,let contributions=result.data else {self.pluginPages=[];return}
        self.pluginPages=contributions.compactMap {item in
          guard ["sidebar","settings"].contains(item.kind),let owner=installed.first(where:{$0.active && $0.runtimeID==item.plugin}) else {return nil}
          return PluginPage(source:owner.source,package:owner.package,version:owner.version,contribution:item,
                            workbench:owner.selected?.manifest.client?.slots.contains("dunlin.workbench") == true)
        } + installed.filter{$0.active && ($0.selected?.manifest.client?.slots.contains("dunlin.workbench") ?? false)}.map {owner in
          PluginPage(source:owner.source,package:owner.package,version:owner.version,contribution:NativeContribution(id:"react:"+owner.runtimeID,plugin:owner.runtimeID,kind:"sidebar",title:pluginWorkbenchTitle(owner.package),command:nil,name:nil,scheme:nil,tokens:nil,body:nil,actions:nil,sections:nil))
        }
      }
    }
  }
}
struct PluginPageView: View {
  @EnvironmentObject var store: WorkspaceStore
  let pageID:String
  var showsTitle = true
  @State private var command:ExtensionCommandSelection?
  @State private var actionError=""
  @State private var loadingAction=false
  var body: some View {
    Group {
      if let client=store.pluginClients.first(where:{"react:"+$0.runtimeID==pageID}) {
        PluginWorkbenchView(client:client)
      } else if let page=store.pluginPages.first(where:{$0.id==pageID}) {
        ScrollView {VStack(alignment:.leading,spacing:24) {
          if showsTitle { Text(page.contribution.title ?? page.package).font(.title2.bold()) }
          Text("\(page.package) · \(page.version)").font(.callout).foregroundStyle(.secondary)
          Divider()
          if let body=page.contribution.body {Text(body).textSelection(.enabled)}
          ForEach(page.contribution.sections ?? []) {section in
            GroupBox(section.title) {Text(section.body).frame(maxWidth:.infinity,alignment:.leading).textSelection(.enabled).padding(12)}
          }
          HStack {
            ForEach(page.contribution.actions ?? []) {action in
              Button(action.title) { open(action,from:page) }.disabled(loadingAction)
            }
          }
          if !actionError.isEmpty { Text(actionError).foregroundStyle(.red) }
        }.padding(30).frame(maxWidth:.infinity,alignment:.leading)}
      } else {ContentUnavailableView(appText("plugin_page.plugin_page_available_784657573"),systemImage:"puzzlepiece.extension",description:Text(appText("plugin_page.plugin_may_36c691245"))).frame(maxWidth:.infinity,maxHeight:.infinity)}
    }.sheet(item:$command,onDismiss:store.refreshPluginPages) {selection in ExtensionCommandSheet(selection:selection)}
      .onChange(of:store.identityEpoch) { _,_ in command=nil;loadingAction=false;actionError="" }
  }
  private func open(_ action:ContributionAction,from page:PluginPage){
    actionError=""
    let client=store.pluginClients.first {
      $0.runtimeID==page.contribution.plugin && $0.source==page.source &&
        $0.package==page.package && $0.version==page.version
    }
    guard page.workbench else {
      command=ExtensionCommandSelection(source:page.source,package:page.package,command:action.command,
                                        title:action.title,version:page.version,instance:client?.instance)
      return
    }
    // 同一工作台也可发布侧栏和设置按钮。不能从这些按钮绕开菜单的声明校验。
    guard let client else { actionError=appText("plugin_page.plugin_instance_changed_reopen_ab87ecb77");return }
    let chat=store.selected ?? store.chats.first(where:{!$0.archived})?.id
    loadingAction=true
    store.extensionRequest(client.owner.merging(["op":"extensions.workbenchCommands","digest":client.digest]){_,new in new},
                           as:PluginWorkbenchMenu.self) { response in
      loadingAction=false
      let prefix=client.runtimeID+":"
      let name=action.command.hasPrefix(prefix) ? String(action.command.dropFirst(prefix.count)):action.command
      guard response.ok,let menu=response.data,let item=menu.commands.first(where:{$0.command==name}),
            store.pluginClients.contains(where:{$0.ownerID==client.ownerID}),
            item.arguments != "slash" || chat != nil else {
        actionError=appText("plugin_page.command_available_3f72ee0d7");return
      }
      command=menu.selection(item,client:client,epoch:store.identityEpoch,chat:chat)
    }
  }
}
