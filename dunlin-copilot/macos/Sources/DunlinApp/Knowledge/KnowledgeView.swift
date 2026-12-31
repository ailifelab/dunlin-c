import CDesktop
import AppKit
import SwiftUI

struct KnowledgePage:Decodable {let rows:[KnowledgeNode];let next:Int64;let hasMore:Bool}
private struct KnowledgeSearchPage:Decodable {
  let rows, related:[KnowledgeNode]
  let next:String?
  let semantic:String?
  let vectorPartial, lexicalPartial, resultPartial, indexing:Bool?
}
struct MemorySubject:Decodable,Identifiable {let id:String;let name:String;let kind:String}
struct MemorySelection:Identifiable {
  var id=UUID();var chat="";var sequence = -1;var sourceHash="";var text="";var role="user"
}
extension WorkspaceStore {
  func cancelLocalQuery() {
    localQueryWorker?.cancel()
    localQueryWorker = nil
  }

  fileprivate func searchKnowledge(_ body:[String:Any], completion:@escaping(WorkspaceReply<KnowledgeSearchPage>)->Void) {
    cancelLocalQuery()
    guard let handle, !terminating, pendingIdentitySwitch == nil,
          let bytes = try? JSONSerialization.data(withJSONObject:body) else {
      completion(WorkspaceReply(ok:false,error:appText("knowledge.identity_unable_retrieval_2e114ef1b"),data:nil))
      return
    }
    let page = String(decoding:bytes,as:UTF8.self)
    let epoch = identityEpoch
    let worker = LocalIndexWorker(store:handle,queue:queue,directory:directory)
    localQueryWorker = worker
    DispatchQueue.global(qos:.userInitiated).async {
      let result = self.decode(worker.query(page),as:WorkspaceReply<KnowledgeSearchPage>.self)
      DispatchQueue.main.async {
        guard self.identityEpoch == epoch, self.localQueryWorker === worker else { return }
        self.localQueryWorker = nil
        completion(result ?? WorkspaceReply(ok:false,error:appText("knowledge.knowledge_services_did_return_bc002163f"),data:nil))
      }
    }
  }

  func knowledgeRequest<T:Decodable>(_ body:[String:Any],as:T.Type,completion:@escaping(WorkspaceReply<T>)->Void){
    guard let handle,let data=try? JSONSerialization.data(withJSONObject:body),let raw=String(data:data,encoding:.utf8) else{return}
    let epoch=identityEpoch
    let principal = currentIdentity?.id ?? ""
    queue.async{let result=self.decode(dc_identity_knowledge_call(handle.raw,principal,raw),as:WorkspaceReply<T>.self) ?? WorkspaceReply(ok:false,error:appText("knowledge.knowledge_services_did_return_bc002163f"),data:nil);DispatchQueue.main.async{if self.identityEpoch==epoch{completion(result)}}}
  }
  func registerMemorySubjects(){
    for identity in identities where !identity.hidden {knowledgeRequest(["op":"memory.subject.add","id":identity.id,"name":identity.name,"kind":identity.kind],as:NoData.self){_ in}}
  }
  func remember(_ message:Message){guard let chat=selected,let sequence=message.sequence,let hash=message.sourceHash else{error=appText("knowledge.message_lacks_stable_source_29c787e4b");return};remembering=MemorySelection(chat:chat,sequence:sequence,sourceHash:hash,text:message.content,role:message.role)}
}
enum KnowledgePageRoute {
  case overview, memory, documents
  var title:String {
    switch self {
    case .overview: appText("settings.memory")
    case .memory: appText("knowledge.personal_memory_c6f0148b3")
    case .documents: appText("knowledge.knowledge_base_975b35f9c")
    }
  }
}

struct KnowledgeView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var choosingShared: Bool?

  var body: some View {
    if store.knowledgePage == .overview {
      VStack(alignment: .leading, spacing: 16) {
        card {
          HStack(alignment: .firstTextBaseline) {
            Text(appText("knowledge.personalized_memory_71a35edb7")).font(.headline)
            Spacer()
            Toggle(appText("knowledge.personalized_memory_71a35edb7"), isOn: $store.knowledgePreferences.memory)
              .labelsHidden().toggleStyle(.switch).accessibilityIdentifier("memory.enabled")
          }
          Text(appText("knowledge.candidates_drawn_submitted_dc70cb7e2"))
          Text(appText("knowledge.directive_takes_precedence_17a928423"))
        }
        card {
          Text(appText("knowledge.knowledge_base_975b35f9c")).font(.headline)
          Text(appText("knowledge.project_documents_instructions_b9a717cbd"))
          HStack {
            Text(appText("knowledge.private_family_project_informa_fbbdddfb8"))
            Spacer()
            Button { store.knowledgePage = .documents } label: {
              Text(appText("knowledge.managing_knowledge_base_9c8670b57"))
            }.buttonStyle(.bordered)
              .accessibilityIdentifier("knowledge.manage")
          }
        }
        card {
          Text(appText("knowledge.correct_forget_da26c921f")).font(.headline)
          Text(appText("knowledge.view_source_modify_preference__41d894ef9"))
          Text(appText("knowledge.removing_source_chats_cleans_u_e8e18baec"))
        }
        HStack(spacing: 24) {
          Button(appText("knowledge.look_my_memory_2bb5c9060")) { openMemory(shared:false) }.accessibilityIdentifier("memory.personal")
          Button(appText("knowledge.checking_family_memory_sharing_695fb56db")) { openMemory(shared:true) }.accessibilityIdentifier("memory.household")
        }.buttonStyle(.link).foregroundStyle(store.themeTint)
      }.sheet(isPresented: Binding(get:{choosingShared != nil},set:{if !$0 {choosingShared=nil}})) {
        let shared = choosingShared == true
        let choices = eligible(shared:shared)
        VStack(alignment:.leading,spacing:18) {
          Text(shared ? appText("knowledge.choose_family_share_identity_9a577e516") : appText("knowledge.selection_personal_identity_7830b8f63")).font(.title2)
          if choices.isEmpty {
            Text(appText("knowledge.status_does_87761b22a")).foregroundStyle(.secondary)
            Button(appText("knowledge.management_identity_family_fe4dd769b")) { choosingShared=nil;store.settingsSection="身份与家庭" }
          } else {
            ForEach(choices) { identity in
              Button(identity.interfaceName) { choosingShared=nil;store.selectSettledIdentity(identity,openMemory:true) }
            }
          }
          HStack{Spacer();Button(appText("common.cancel")){choosingShared=nil}}
        }.padding(24).frame(minWidth:360).settingsSheetSurface(store)
      }
    } else {
      KnowledgeLibrary(isMemory:store.knowledgePage == .memory).id(store.knowledgePage)
    }
  }

  private func card<Content:View>(@ViewBuilder content:()->Content)->some View {
    VStack(alignment:.leading,spacing:10,content:content)
      .padding(18).frame(maxWidth:.infinity,alignment:.topLeading)
      .background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
  }

  private func eligible(shared:Bool)->[DesktopIdentity] {
    guard let current=store.currentIdentity else{return []}
    return store.identities.filter { candidate in
      guard !candidate.hidden else{return false}
      if shared{return candidate.kind=="shared" && candidate.members.contains(current.id)}
      return candidate.kind=="person" && current.members.contains(candidate.id)
    }
  }

  private func openMemory(shared:Bool) {
    guard let current=store.currentIdentity else{return}
    if (current.kind=="shared") == shared {store.knowledgePage = .memory;return}
    let candidates=eligible(shared:shared)
    if candidates.count==1 {store.selectSettledIdentity(candidates[0],openMemory:true)}
    else {choosingShared=shared}
  }
}

private struct KnowledgeLibrary:View {
  let isMemory:Bool
  private var mode:String {isMemory ? "memory":"knowledge"}
  @EnvironmentObject var store:WorkspaceStore
  @State private var scopeChoice="global"
  @State private var rows:[KnowledgeNode]=[];@State private var subjects:[MemorySubject]=[]
  @State private var query="";@State private var hits:[KnowledgeNode]=[];@State private var error=""
  @State private var searchCursor:String?
  @State private var searchRequest:UUID?
  @State private var showingSearch=false
  @State private var hybridSearch=false
  @State private var hybridPartial=false
  @State private var laterSearchPage=false
  @State private var next:Int64=0;@State private var hasMore=false
  @State private var newMemory=false;@State private var editing:KnowledgeNode?;@State private var document=false;@State private var details:KnowledgeNode?
  var scope:String{scopeChoice.hasPrefix("project:") ? "project":scopeChoice.hasPrefix("chat:") ? "chat":"global"}
  var scopeID:String{scopeChoice=="global" ? "":String(scopeChoice.dropFirst(scopeChoice.hasPrefix("project:") ? 8:5))}
  var body:some View {
    VStack(alignment:.leading,spacing:22){
      Button(appText("knowledge.return_memory_knowledge_base_bf344eeee")){store.knowledgePage = .overview}.accessibilityIdentifier("knowledge.back")
      HStack {
        Text((store.currentIdentity?.interfaceName ?? appText("skills.identity_febfae60a")) + (isMemory ? appText("knowledge.memory_12ebb3907"):appText("knowledge.information_f6b4977da"))).font(.headline)
        Spacer()
        Button(isMemory ? appText("knowledge.add_memory_a0f65e7bd") : appText("knowledge.add_information_0a761a60a")){if isMemory {newMemory=true}else{document=true}}
          .buttonStyle(.borderedProminent).accessibilityIdentifier(isMemory ? "memory.add":"knowledge.add")
      }
      KnowledgeGraphBrowser(roots: rows).id(store.identityEpoch)
      if isMemory {
      Picker(appText("knowledge.scope_role_c5101b778"),selection:$scopeChoice){Text(appText("knowledge.status_6f5e4fbab")).tag("global");ForEach(store.projects){Text(appText("catalog.item_3502bf77e")+$0.name).tag("project:"+$0.id)};if let chat=store.selectedChat{Text(appText("knowledge.dialogue_40dcf759f")+chat.title).tag("chat:"+chat.id)}}
      Text(mode=="memory" ? appText("knowledge.candidates_need_56b81363c"):appText("knowledge.local_block_search_keep_18fdf9c75"))
        .font(.callout).foregroundStyle(.secondary)
      }
      if !isMemory {
        LocalIndexControls().id(store.identityEpoch)
        ForEach(rows){ item in documentCard(item) }
      }
      if isMemory {
      if let chat=store.selectedChat {
        Toggle(appText("knowledge.allow_learning", chat.title), isOn: Binding(get:{learningEnabled == true},set:setSourcePolicy))
          .disabled(learningEnabled == nil || learningSaving).accessibilityIdentifier("memory.chat.learning")
      }
      searchField(appText("knowledge.search_confirmed_memories_2c85f08a5"))
      if !query.isEmpty {ForEach(hits){hit in Button{details=hit}label:{VStack(alignment:.leading,spacing:5){Text(hit.name).font(.headline);Text(hit.body.text ?? "").lineLimit(3).font(.callout).foregroundStyle(.secondary)}.frame(maxWidth:.infinity,alignment:.leading)}.buttonStyle(.plain)}}
      searchNavigation
      }
      if rows.isEmpty {ContentUnavailableView(mode=="memory" ? appText("knowledge.don_remember_yet_6473b8226"):appText("knowledge.information_yet_75b480f16"),systemImage:mode=="memory" ? "brain.head.profile":"books.vertical",description:Text(mode=="memory" ? appText("knowledge.add_manually_3745f77e1"):appText("knowledge.imported_text_retrieved_e1a146e37")))}
      if isMemory { ForEach(rows){item in
        GroupBox {
          VStack(alignment:.leading,spacing:12){
            HStack{Label(item.kind=="memory" ? kind(item.body.kind ?? "fact"):item.name,systemImage:item.kind=="memory" ? "brain.head.profile":"doc.text").font(.headline);Spacer();if item.kind=="memory"{Text(status(item)).font(.caption).foregroundStyle(.secondary)}}
            Text(item.body.text ?? "").font(.callout).lineLimit(item.kind=="document" ? 3:8).textSelection(.enabled)
            if item.kind=="memory" {Text(appText("knowledge.object_source_3ac38bd8d", "\(subjects.first{$0.id==item.body.subject}?.name ?? item.body.subject ?? "")", "\(item.sourceChat.isEmpty ? appText("knowledge.manually_save_1bbb28053"):item.body.sourceRole=="user" ? appText("knowledge.user_words_27adc713b"):appText("knowledge.agent_tool_record_d02da00c9"))")).font(.caption).foregroundStyle(.secondary)}
            HStack {
              if item.kind=="memory" {
                if item.body.status != "confirmed"{Button(appText("common.confirm")){change(item,status:"confirmed")}}else{Button(appText("knowledge.pause_f0bb107c1")){change(item,status:"proposed")}}
                Button(appText("knowledge.corrigendum_00eab2bcd")){editing=item}
              }
              Button(appText("knowledge.source_details_1816788da")){details=item};Spacer();Button(appText("knowledge.delete_0552e329c"),role:.destructive){remove(item)}
            }.font(.callout)
          }.padding(12)
        }
      }
      }
      if hasMore{Button(appText("agent_task_progress.load_more_af90a08fe")){load(more:true)}}
      if !isMemory {
        Text(appText("knowledge.chat_retrieval_only_covers_4c831297a")).foregroundStyle(.secondary)
        DisclosureGroup(appText("knowledge.retrieval_settings_879da89f8")) {
          VStack(alignment:.leading,spacing:10) {
            Toggle(appText("knowledge.retrieving_knowledge_base_acco_4ac88120a"),isOn:$store.knowledgePreferences.rag)
            Picker(appText("index_settings.retrieving_range_8d1e6ff11"),selection:$scopeChoice) {
              Text(appText("skills.identity_febfae60a")).tag("global");ForEach(store.projects){Text($0.name).tag("project:"+$0.id)}
            }
            searchField(appText("knowledge.search_information_12560edf6"))
            ForEach(hits){hit in Button(hit.relatedTo==nil ? hit.name : hit.name+appText("knowledge.side_side_footage_eb6fb2ed4")){details=hit}}
            searchNavigation
          }.padding(10)
        }
      }
      if !error.isEmpty{Text(knowledgeReason(error)).foregroundStyle(.red).textSelection(.enabled)}
    }.onAppear{load();loadSubjects();readSourcePolicy()}.onChange(of:store.selected){_,_ in readSourcePolicy()}
      .onChange(of:scopeChoice){_,_ in load();clearSearch()}
      .onChange(of:query){_,_ in clearSearch()}
      .onChange(of:store.localIndexUpdating){_,updating in if updating {clearSearch()}}
      .onReceive(store.knowledgeProjectRemoved) { project in
        rows.removeAll { $0.scope == "project" && $0.scopeID == project }
        clearSearch()
        if scopeChoice == "project:" + project { scopeChoice = "global" }
        else { load() }
      }
      .onChange(of:store.identityEpoch){_,_ in rows=[];clearSearch();subjects=[];scopeChoice="global";editing=nil;details=nil;newMemory=false;document=false;load();loadSubjects()}
      .onDisappear {clearSearch()}
      .sheet(isPresented:$newMemory,onDismiss:{loadSubjects();load();clearSearch()}){MemoryEditor(scope:scope,scopeID:scopeID)}
      .sheet(item:$editing,onDismiss:{load();clearSearch()}){node in MemoryEditor(node:node)}
      .sheet(isPresented:$document,onDismiss:{load();clearSearch()}){KnowledgeImportView(scope:scope=="chat" ? "global":scope,scopeID:scope=="chat" ? "":scopeID)}
      .sheet(item:$details){node in KnowledgeDetailView(node:node)}
      .sheet(item:$moving){node in KnowledgeScopeSheet(node:node){load();clearSearch()}}
  }
  private func searchField(_ prompt: String) -> some View {
    HStack {
      TextField(prompt, text: $query).textFieldStyle(.roundedBorder).onSubmit(search)
      Button(appText("tool_records.find_3003318e7"), action: search)
    }
  }

  @ViewBuilder private var searchNavigation:some View {
    if searchRequest != nil {ProgressView(appText("knowledge.retrieving_1dad8492f")).controlSize(.small)}
    if showingSearch && hits.isEmpty {Text(isMemory ? appText("knowledge.there_matching_memory_40767ca0a"):appText("knowledge.there_matching_information_6149ec2c8")).foregroundStyle(.secondary)}
    if hybridSearch {
      HStack {
        Text(hybridPartial ? appText("knowledge.keywords_semantics_results_par_e3a533698"):appText("knowledge.keywords_semantic_results_eba4be78a")).foregroundStyle(.secondary)
        Button(appText("knowledge.read_keyword_results_only_1f2e5d9d9")){searchPage(nil,lexicalOnly:true)}
          .accessibilityIdentifier("knowledge.search.keywords")
      }.disabled(searchRequest != nil)
    }
    if laterSearchPage || searchCursor != nil {
      HStack {
        if laterSearchPage {Button(appText("knowledge.search_first_page_d89b0ba9e")){searchPage(nil,lexicalOnly:true)}}
        if let cursor=searchCursor {
          Button(appText("common.next")){searchPage(cursor)}.accessibilityIdentifier("knowledge.search.next")
        }
      }.disabled(searchRequest != nil)
    }
  }
  @State private var learningEnabled:Bool?
  @State private var learningSaving=false
  private func readSourcePolicy(){
    learningEnabled=nil
    guard let chat=store.selected, isMemory else{return}
    store.knowledgeRequest(["op":"memory.source.policy","chat":chat],as:[String:Bool].self){r in
      guard store.selected==chat else{return}
      if r.ok { learningEnabled=r.data?["enabled"] }else{error=r.error ?? appText("knowledge.reading_failed_6aa27f14b")}
    }
  }
  private func setSourcePolicy(_ enabled:Bool){
    guard let chat=store.selected else{return}
    learningSaving=true
    store.knowledgeRequest(["op":"memory.source.policy","chat":chat,"enabled":enabled],as:[String:Bool].self){r in
      learningSaving=false
      guard store.selected==chat else{return}
      if r.ok {learningEnabled=r.data?["enabled"];clearSearch()}else{error=r.error ?? appText("common.save_error")}
    }
  }
  @State private var moving:KnowledgeNode?
  @State private var refreshed:String?
  private func documentCard(_ item:KnowledgeNode)->some View {
    VStack(alignment:.leading,spacing:12) {
      HStack {
        Text(item.name).font(.headline)
        Spacer()
        Text(refreshed == item.id ? appText("knowledge.index_updated_9567a8e64"):appText("knowledge.retrievable_0f47508d0"))
          .font(.caption).frame(minWidth:130).padding(.horizontal,10).padding(.vertical,3)
          .background(store.themeTint.opacity(0.12),in:Capsule())
      }
      Text(item.scope == "project" ? appText("knowledge.project_visible_6393f2c8d") + (store.projects.first(where:{$0.id == item.scopeID})?.name ?? item.scopeID)
           : store.currentIdentity?.kind == "shared" ? appText("knowledge.family_sharing_leave_original_f2816b291") : appText("knowledge.private_one_original_7ce2c7959"))
        .font(.callout).foregroundStyle(.secondary)
      HStack(spacing:16) {
        Button(appText("skills.view_source_209d14597")){details=item}.accessibilityIdentifier("knowledge.source."+item.id)
        Button(appText("knowledge.change_scope_61d047858")){moving=item}.accessibilityIdentifier("knowledge.scope."+item.id)
        Button(appText("knowledge.update_index_31a4c53e2")){
          store.knowledgeRequest(["op":"knowledge.reindex","id":item.id,"revision":item.revision],as:KnowledgeNode.self){r in
            if r.ok {refreshed=item.id;error="";clearSearch()}else{error=r.error ?? appText("knowledge.update_failed_ec99e5c45")}
          }
        }.accessibilityIdentifier("knowledge.reindex."+item.id)
        Button(appText("knowledge.delete_0552e329c"),role:.destructive){remove(item)}.accessibilityIdentifier("knowledge.remove."+item.id)
      }.buttonStyle(.link).foregroundStyle(store.themeTint)
    }.padding(22).frame(maxWidth:.infinity,minHeight:131,alignment:.topLeading)
      .background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
  }
  private func load(more:Bool=false){let op=mode=="memory" ? "memory.list":"knowledge.list",selectedScope=scopeChoice;store.knowledgeRequest(["op":op,"scope":isMemory ? scope:"all","scopeID":isMemory ? scopeID:"","after":more ? next:0,"limit":30],as:KnowledgePage.self){r in guard scopeChoice==selectedScope,(mode=="memory" ? "memory.list":"knowledge.list")==op else{return};if let page=r.data,r.ok{rows=more ? rows+page.rows:page.rows;next=page.next;hasMore=page.hasMore;error=""}else{error=r.error ?? appText("knowledge.reading_failed_6aa27f14b")}}}
  private func loadSubjects(){store.knowledgeRequest(["op":"memory.subjects"],as:[MemorySubject].self){r in subjects=r.data ?? []}}
  private func clearSearch(){
    store.cancelLocalQuery()
    hits=[];searchCursor=nil;searchRequest=nil;showingSearch=false;laterSearchPage=false
    hybridSearch=false;hybridPartial=false
  }
  private func search(){
    clearSearch()
    if !query.isEmpty {searchPage(nil)}
  }
  private func searchPage(_ cursor:String?,lexicalOnly:Bool=false){
    let request=UUID()
    searchRequest=request
    var body:[String:Any]=["op":"knowledge.search.page","scope":scope,"scopeID":scopeID,
                           "query":query,"kind":isMemory ? "memory":"chunk","related":!isMemory]
    if let cursor {body["cursor"]=cursor}
    let display:(WorkspaceReply<KnowledgeSearchPage>)->Void = {reply in
      guard searchRequest==request else{return}
      searchRequest=nil
      guard let page=reply.data, reply.ok else{
        clearSearch()
        error=reply.error ?? appText("knowledge.search_failed_2b19c4374")
        return
      }
      hits=page.rows+page.related
      searchCursor=page.next
      showingSearch=true
      hybridSearch=page.semantic=="used"
      hybridPartial=page.vectorPartial==true || page.lexicalPartial==true ||
        page.resultPartial==true || page.indexing==true
      laterSearchPage=cursor != nil
      error=""
    }
    if lexicalOnly || cursor != nil {store.knowledgeRequest(body,as:KnowledgeSearchPage.self,completion:display)}
    else {store.searchKnowledge(body,completion:display)}
  }
  private func change(_ item:KnowledgeNode,status:String){store.knowledgeRequest(["op":"memory.update","id":item.id,"revision":item.revision,"status":status],as:KnowledgeNode.self){r in if r.ok{load();clearSearch()}else{error=r.error ?? appText("common.save_error")}}}
  private func remove(_ item:KnowledgeNode){let a=NSAlert();a.messageText=item.kind=="memory" ? appText("knowledge.remove_memory_a071de661"):appText("knowledge.deleting_information_81f043607");a.informativeText=appText("knowledge.use_retrieve_personalize_9015e255a");a.addButton(withTitle:appText("common.delete"));a.addButton(withTitle:appText("common.cancel"));a.buttons[0].keyEquivalent="";a.window.defaultButtonCell=nil;guard a.runModal() == .alertFirstButtonReturn else{return};store.knowledgeRequest(["op":item.kind=="memory" ? "memory.remove":"knowledge.remove","id":item.id,"revision":item.revision],as:NoData.self){r in if r.ok{load();clearSearch()}else{error=r.error ?? appText("common.save_error")}}}
  private func kind(_ s:String)->String {s=="preference" ? appText("knowledge.preferences_58cc643c3"):s=="inference" ? appText("knowledge.inference_465edc3aa"):appText("knowledge.factual_statement_a294c7a4a")}
  private func status(_ item:KnowledgeNode)->String {if let expires=item.body.expiresAt,expires>0,expires<Int64(Date().timeIntervalSince1970){return appText("knowledge.expired_2fe0e3339")};return item.body.status=="confirmed" ? appText("extensions.confirmed_d56a511f4"):item.body.status=="rejected" ? appText("grant_cancellation.rejected_f098218a3"):appText("knowledge.confirmed_a8b0bd9c6")}
}
private struct NewMemorySubject: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @State private var name = ""
  @State private var kind = "person"
  @State private var saving = false
  @State private var error = ""
  var onCreated: (MemorySubject) -> Void

  private var trimmed: String { name.trimmingCharacters(in: .whitespacesAndNewlines) }

  var body: some View {
    VStack(alignment: .leading, spacing: 16) {
      Text(appText("knowledge.add_description_object_9bcd6ec3c")).font(.title2.weight(.semibold))
      Text(appText("knowledge.adds_only_objects_556f75ba1"))
        .font(.callout).foregroundStyle(.secondary)
      Picker(appText("knowledge.object_type_96443b9d6"), selection: $kind) {
        Text(appText("knowledge.personal_15dec5079")).tag("person")
        Text(appText("knowledge.groups_d14fc4b5a")).tag("shared")
      }.pickerStyle(.segmented).disabled(saving)
      TextField(appText("chat_schedule.name_d44e9b3d3"), text: $name).textFieldStyle(.roundedBorder).disabled(saving)
        .accessibilityIdentifier("memory.subject.name")
      if !error.isEmpty { Text(error).foregroundStyle(.red) }
      HStack {
        Spacer()
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss).disabled(saving)
        Button(appText("knowledge.add_select_71039c2c2"), action: add).buttonStyle(.borderedProminent)
          .disabled(trimmed.isEmpty || saving).accessibilityIdentifier("memory.subject.save")
      }
    }.padding(24).frame(width: 430).interactiveDismissDisabled(saving)
      .onChange(of: store.identityEpoch) { _, _ in dismiss() }
  }

  private func add() {
    guard !saving, !trimmed.isEmpty else { return }
    // 共享服务按 ID 更新记录。新建对象必须使用新 ID，不能通过同名覆盖现有身份。
    let item = MemorySubject(id: UUID().uuidString, name: trimmed, kind: kind)
    saving = true
    store.knowledgeRequest(["op": "memory.subject.add", "id": item.id, "name": item.name, "kind": item.kind],
                           as: NoData.self) { reply in
      saving = false
      guard reply.ok else {
        error = reply.error == "invalid_subject" ? appText("knowledge.name_invalid_5ae7f68c9") : appText("knowledge.save_failed_try_again_3461df8de")
        return
      }
      onCreated(item)
      dismiss()
    }
  }
}

struct MemoryEditor:View {
  @State private var addingSubject = false
  @EnvironmentObject var store:WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  var selection:MemorySelection?;var node:KnowledgeNode?;var scope="global";var scopeID=""
  @State private var text="";@State private var subject="";@State private var kind="preference";@State private var independent=false
  @State private var expires=false;@State private var date=Date().addingTimeInterval(30*86400)
  @State private var subjects:[MemorySubject]=[];@State private var error="";@State private var busy=false;@State private var id=UUID().uuidString
  var body:some View {
    VStack(alignment:.leading,spacing:20){
      Text(node==nil ? appText("knowledge.save_memory_candidates_bfd90651a"):appText("knowledge.correct_memory_0296d654a")).font(.title2.weight(.semibold))
      Form {
        HStack {
          Picker(appText("knowledge.synchronising_folder_32db5a575"), selection: $subject) {
            ForEach(subjects) { Text($0.name).tag($0.id) }
          }.disabled(node != nil || busy).accessibilityIdentifier("memory.subject")
          if node == nil {
            Button(appText("knowledge.add_object_b7ceaf9b3")) { addingSubject = true }.disabled(busy)
              .accessibilityIdentifier("memory.subject.add")
          }
        }
        Picker(appText("knowledge.type_ba40014ff"),selection:$kind){Text(appText("knowledge.preferences_58cc643c3")).tag("preference");Text(appText("knowledge.factual_statement_a294c7a4a")).tag("fact");Text(appText("knowledge.inference_465edc3aa")).tag("inference")}.disabled(node != nil)
        if node==nil{Toggle(appText("knowledge.settings_validity_period_5f2845b9d"),isOn:$expires);if expires{DatePicker(appText("knowledge.valid_until_4874fa5d4"),selection:$date)}}
      }.formStyle(.grouped).frame(height:node==nil ? 180:110)
      TextEditor(text:$text).font(.body).frame(minHeight:100,maxHeight:180).border(.quaternary)
      if let selection {DisclosureGroup(appText("knowledge.view_source_original_8c3d40e2f", "\(selection.role)")){ScrollView{Text(selection.text).font(.callout).textSelection(.enabled)}.frame(maxHeight:120)};Toggle(appText("knowledge.save_independently_save_after__7852e0896"),isOn:$independent)}
      Text(appText("knowledge.candidates_confirmed_character_3685fe341")).font(.caption).foregroundStyle(.secondary)
      if !error.isEmpty{Text(knowledgeReason(error)).foregroundStyle(.red)}
      HStack{Spacer();SheetDismissButton(appText("common.cancel"), dismiss: dismiss).disabled(busy);Button(node==nil ? appText("knowledge.save_candidates_056ad86ef"):appText("knowledge.save_corrections_529ad4582")){save()}.buttonStyle(.borderedProminent).disabled(text.isEmpty||subject.isEmpty||busy)}
    }.padding(28).frame(width:700,height:660).onAppear{
      text=node?.body.text ?? ((selection?.text.utf8.count ?? 0)<=4096 ? selection?.text ?? "":"");subject=node?.body.subject ?? store.currentIdentity?.id ?? "local";kind=node?.body.kind ?? "preference"
      store.knowledgeRequest(["op":"memory.subjects"],as:[MemorySubject].self){r in subjects=r.data ?? [];error=r.error ?? ""}
    }
    .sheet(isPresented: $addingSubject) {
      NewMemorySubject { created in
        subjects.append(created)
        subject = created.id
      }
    }
  }
  private func save(){
    busy=true;var r:[String:Any]
    if let node{r=["op":"memory.update","id":node.id,"revision":node.revision,"status":node.body.status ?? "proposed","text":text]}
    else{r=["op":"memory.create","id":id,"text":text,"kind":kind,"subject":subject,"scope":scope,"scopeID":scopeID,"expiresAt":expires ? Int64(date.timeIntervalSince1970):0,"independent":independent];if let selection{r["sourceChat"]=selection.chat;r["sourceSequence"]=selection.sequence;r["sourceHash"]=selection.sourceHash}}
    store.knowledgeRequest(r,as:KnowledgeNode.self){r in busy=false;if r.ok{dismiss()}else{error=r.error ?? appText("common.save_error")}}
  }
}
struct KnowledgeImportView:View {
  @EnvironmentObject var store:WorkspaceStore;@Environment(\.dismiss) private var dismiss
  var scope:String;var scopeID:String
  @State private var name="";@State private var text="";@State private var error="";@State private var busy=false;@State private var id=UUID().uuidString
  var body:some View {
    VStack(alignment:.leading,spacing:18){Text(appText("knowledge.importing_knowledge_8637501c9")).font(.title2.weight(.semibold));TextField(appText("knowledge.name_information_5e91097d3"),text:$name).textFieldStyle(.roundedBorder);HStack{Button(appText("knowledge.select_utf_file_9f8c30a03")){choose()};Spacer();Text(appText("interface.bytes", "\(text.utf8.count)")).font(.caption).foregroundStyle(.secondary)};TextEditor(text:$text).font(.system(.body, design: .monospaced)).border(.quaternary);Text(appText("knowledge.saves_original_text_9be5e2eb8")).font(.caption).foregroundStyle(.secondary);if !error.isEmpty{Text(knowledgeReason(error)).foregroundStyle(.red)};HStack{Spacer();SheetDismissButton(appText("common.cancel"), dismiss: dismiss);Button(appText("knowledge.save_information_c0a70fcb5")){save()}.buttonStyle(.borderedProminent).disabled(name.isEmpty||text.isEmpty||text.utf8.count>262144||busy)}}.padding(28).frame(width:760,height:620)
  }
  private func choose(){let p=NSOpenPanel();p.canChooseDirectories=false;p.allowsMultipleSelection=false;guard p.runModal() == .OK,let url=p.url else{return};do{let n=(try url.resourceValues(forKeys:[.fileSizeKey])).fileSize ?? Int.max;guard n<=262144 else{error=appText("knowledge.information_up_kib_deadf93cd");return};text=try String(contentsOf:url,encoding:.utf8);name=url.lastPathComponent}catch{self.error=error.localizedDescription}}
  private func save(){busy=true;store.knowledgeRequest(["op":"knowledge.add","id":id,"name":name,"text":text,"scope":scope,"scopeID":scopeID],as:KnowledgeNode.self){r in busy=false;if r.ok{dismiss()}else{error=r.error ?? appText("common.save_error")}}}
}
struct KnowledgeDetailView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let node: KnowledgeNode
  @State private var related: [KnowledgeNode] = []
  @State private var source:KnowledgeSourceLocation?
  @State private var document:KnowledgeNode?
  @State private var sourceError = ""
  @State private var openingDocument = false

  private func invalidateSource() {
    source = nil
    document = nil
    related = []
    openingDocument = false
    sourceError = "knowledge_source_changed"
  }

  private func resolveSource(_ completion: @escaping (KnowledgeSourceLocation?) -> Void) {
    guard sourceError.isEmpty else { return }
    store.knowledgeRequest(["op":"knowledge.source","id":node.id,"revision":node.revision,
      "sourceHash":node.sourceHash,"scope":node.scope,"scopeID":node.scopeID],as:KnowledgeSourceLocation.self) { result in
      guard sourceError.isEmpty else { return }
      completion(result.ok ? result.data : nil)
    }
  }

  private func readDocument(_ location: KnowledgeSourceLocation? = nil) {
    guard sourceError.isEmpty else { return }
    openingDocument = true
    store.knowledgeRequest(["op":"graph.get","id":location?.document ?? node.id],as:KnowledgeNode.self) { result in
      guard sourceError.isEmpty else { return }
      guard result.ok, let current = result.data else {
        openingDocument = false
        invalidateSource()
        return
      }
      if let location {
        resolveSource { fresh in
          openingDocument = false
          guard let verified = node.verifiedDocument(current, from: location, revalidated: fresh) else {
            invalidateSource()
            return
          }
          document = verified
        }
      } else {
        openingDocument = false
        guard let verified = node.verifiedDocument(current) else {
          invalidateSource()
          return
        }
        document = verified
      }
    }
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      HStack {
        Text(sourceError.isEmpty ? node.name : appText("knowledge.source_changed_c96cc24a6")).font(.title2.weight(.semibold))
        Spacer()
        SheetDismissButton(appText("common.done"), dismiss: dismiss)
      }
      if !sourceError.isEmpty {
        Text(knowledgeReason(sourceError)).foregroundStyle(.red)
        Spacer()
      } else {
        Text(appText("knowledge.revision_6fd65a976", "\(node.revision)", "\(node.scope)", "\(node.owner)"))
          .font(.caption).foregroundStyle(.secondary)
        ScrollView {
          VStack(alignment: .leading, spacing: 20) {
            if node.kind=="chunk" {
              if let source {
                Text(source.text).textSelection(.enabled)
                HStack {
                  Text(appText("knowledge.revised_information_utf_bytes_56f1e6703", "\(source.documentRevision)", "\(source.startByte)", "\(source.endByte)"))
                    .font(.caption.monospaced()).foregroundStyle(.secondary)
                  Spacer()
                  if document == nil {
                    Button(appText("knowledge.view_full_information_8877f92de")) { readDocument(source) }.disabled(openingDocument)
                  }
                }
              } else if sourceError.isEmpty {ProgressView().controlSize(.small)}
              if let document {
                GroupBox(document.name) {Text(document.body.text ?? "").textSelection(.enabled)}
              }
            } else if node.kind == "document" {
              if let document, let body = document.body.text {
                Text(body).textSelection(.enabled)
              } else if sourceError.isEmpty {
                ProgressView().controlSize(.small)
              }
            } else {
              Text(node.body.text ?? node.body.quote ?? "").textSelection(.enabled)
            }
            if !node.sourceChat.isEmpty {
              GroupBox(appText("knowledge.chat_source_87a3e7afb")) {
                VStack(alignment: .leading, spacing: 8) {
                  Text(appText("knowledge.text_a3d561298", "\(node.sourceChat)", "\(node.sourceSequence)"))
                    .font(.caption.monospaced())
                  Text(node.body.sourceQuote ?? appText("knowledge.reference_kept_9417ebafa"))
                    .font(.callout).textSelection(.enabled)
                  Button(appText("knowledge.position_messages_092b65ae4")) {
                    if store.openChat(node.sourceChat, sequence: node.sourceSequence) { dismiss() }
                  }
                }
              }
            }
            ForEach(related) { record in
              GroupBox(appText("knowledge.source_relationship_ac0a7e67e")) {
                Text(record.body.quote ?? record.body.text ?? record.id)
                  .textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
              }
            }
          }
        }
        Text("SHA-256 · \(node.sourceHash)").font(.caption2.monospaced()).textSelection(.enabled)
      }
    }.padding(28).frame(width: 800, height: 650)
      .onReceive(store.knowledgeProjectRemoved) { project in
        if node.scope == "project" && node.scopeID == project { invalidateSource() }
      }
      .onAppear {
        if node.kind == "chunk" {
          resolveSource { fresh in
            if let fresh { source = fresh } else { invalidateSource() }
          }
        } else if node.kind == "document" {
          readDocument()
        } else if node.kind == "memory" {
          store.knowledgeRequest(["op":"graph.neighbors","id":node.id,"type":"derivedFrom"],as:[KnowledgeNode].self) {
            guard sourceError.isEmpty else { return }
            related=$0.data ?? []
          }
        }
      }
  }
}
func knowledgeReason(_ code:String)->String {
  switch code {
  case "identity_not_bound":return appText("knowledge.data_does_86ff100a0")
  case "revision_conflict","revision_conflict_or_storage_error":return appText("knowledge.changed_content_refresh_3aaf15ad5")
  case "stale_search_cursor","invalid_search_cursor":return appText("knowledge.search_results_changed_8b9f2943b")
  case "memory_source_paused":return appText("knowledge.learning_chat_4627ff719")
  case "memory_source_changed","memory_source_missing":return appText("knowledge.source_changed_a28da0bda")
  case "invalid_memory_assertion","invalid_memory_text":return appText("knowledge.check_memory_objects_types_a71fcc56a")
  case "invalid_knowledge_document":return appText("knowledge.information_name_text_eef88dab6")
  case "invalid_knowledge_scope":return appText("knowledge.selected_item_chat_0e94cb991")
  case "knowledge_source_changed":return appText("knowledge.source_information_c6b02d99c")
  default:return code
  }
}

private struct KnowledgeScopeSheet: View {
  @EnvironmentObject var store:WorkspaceStore
  @Environment(\.dismiss) var dismiss
  let node:KnowledgeNode
  let didMove:()->Void
  @State private var project=""
  @State private var saving=false
  @State private var error=""
  var body:some View {
    VStack(alignment:.leading,spacing:18) {
      Text(appText("knowledge.changes_scope_91c69468f")).font(.title2)
      Text(node.name).font(.headline)
      Picker(appText("knowledge.visible_range_4aae96e09"),selection:$project){
        Text(store.currentIdentity?.kind == "shared" ? appText("knowledge.family_sharing_e450c6bf5") : appText("knowledge.private_669630bc1")).tag("")
        ForEach(store.projects){Text(appText("catalog.item_3502bf77e")+$0.name).tag($0.id)}
      }
      if !error.isEmpty{Text(knowledgeReason(error)).foregroundStyle(.red)}
      HStack {
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss)
        Spacer()
        Button(appText("knowledge.save_range_10ebcbdc1")){
          saving=true
          store.knowledgeRequest(["op":"knowledge.move","id":node.id,"revision":node.revision,
            "scope":project.isEmpty ? "global":"project","scopeID":project],as:KnowledgeNode.self){r in
            saving=false
            if r.ok{didMove();dismiss()}else{error=r.error ?? appText("common.save_error")}
          }
        }.buttonStyle(.borderedProminent).disabled(project==node.scopeID || saving)
      }
    }.onAppear{project=node.scopeID}.padding(24).frame(width:430)
  }
}

// 图谱只解码定位、关联校验和展示所需的元数据，不保留原文、证据引文或任意扩展字段。
struct KnowledgeGraphNode: Decodable, Identifiable, Equatable {
  struct Fields: Decodable, Equatable {
    let document, subject, source, target, type: String?
  }
  let id, owner, kind, state, scope, scopeID: String
  let revision, sequence: Int64
  let sourceChat, sourceHash: String
  let sourceSequence: Int
  let body: Fields

  static func validID(_ value: String) -> Bool {
    (1...128).contains(value.utf8.count) && value.utf8.allSatisfy {
      (48...57).contains($0) || (65...90).contains($0) || (97...122).contains($0) ||
        "-_.:/@+".utf8.contains($0)
    }
  }

  func visible(to principal: String) -> Bool {
    guard owner == principal, state == "active", revision > 0, Self.validID(id) else { return false }
    switch scope {
    case "global": guard scopeID.isEmpty else { return false }
    case "project": guard Self.validID(scopeID) else { return false }
    case "chat": guard ["memory","evidence"].contains(kind), Self.validID(scopeID) else { return false }
    default: return false
    }
    switch kind {
    case "relationship":
      return scope == "global" && [body.source,body.type,body.target].allSatisfy { Self.validID($0 ?? "") }
    case "memory": return Self.validID(body.subject ?? "")
    default: return ["document","chunk","evidence"].contains(kind)
    }
  }

  func connects(to target: Self, by edge: String) -> Bool {
    guard scope == target.scope, scopeID == target.scopeID else { return false }
    switch edge {
    case "partOf":
      return kind == "chunk" && target.kind == "document" && body.document == target.id &&
        !sourceHash.isEmpty && sourceHash == target.sourceHash
    case "derivedFrom":
      return kind == "memory" && target.kind == "evidence" && !sourceChat.isEmpty &&
        sourceChat == target.sourceChat && sourceSequence == target.sourceSequence &&
        !sourceHash.isEmpty && sourceHash == target.sourceHash
    default: return true
    }
  }

  var summary: String {
    var value = "\(id) · \(kind) · \(scope)\(scopeID.isEmpty ? "" : "/" + scopeID) · v\(revision)"
    if kind == "relationship", let source = body.source, let type = body.type, let target = body.target {
      value += " · \(source) → \(type) → \(target)"
    } else if kind == "memory", let subject = body.subject { value += appText("knowledge.object_61de68001", "\(subject)") }
    return value
  }
}

struct KnowledgeGraphQuery: Equatable {
  var root = ""
  var edge = "related"
  var incoming = false
  var limit = 10
  var valid: Bool {
    KnowledgeGraphNode.validID(root) && KnowledgeGraphNode.validID(edge) && (1...100).contains(limit)
  }
  struct Snapshot: Equatable {
    let query: KnowledgeGraphQuery
    let root: KnowledgeGraphNode
    let rows: [KnowledgeGraphNode]
    let capped: Bool
    func page(_ offset: Int) -> ArraySlice<KnowledgeGraphNode> {
      rows.dropFirst(offset).prefix(query.limit)
    }
    func canContinue(from previous: Self?, at offset: Int) -> Bool {
      self == previous && offset >= 0 && offset < rows.count && offset.isMultiple(of: query.limit)
    }
  }

  @MainActor func read(_ store: WorkspaceStore, completion: @escaping (Snapshot?) -> Void) {
    guard valid, let owner = store.currentIdentity?.id else { completion(nil); return }
    let lookup = ["op":"graph.get","id":root]
    store.knowledgeRequest(lookup, as: KnowledgeGraphNode.self) { first in
      guard first.ok, let node = first.data, node.id == root, node.visible(to: owner) else {
        completion(nil); return
      }
      let request = ["op": incoming ? "graph.incoming" : "graph.neighbors", "id":root, "type":edge]
      store.knowledgeRequest(request, as: [KnowledgeGraphNode].self) { reply in
        guard reply.ok, let targets = reply.data, targets.count <= 100,
              targets.allSatisfy({ $0.visible(to: owner) }),
              zip(targets, targets.dropFirst()).allSatisfy({ $0.id < $1.id }) else {
          completion(nil); return
        }
        // 分次读取期间根可能已移动或被删除，发布结果前再次校验。
        store.knowledgeRequest(lookup, as: KnowledgeGraphNode.self) { last in
          guard last.ok, last.data == node, store.currentIdentity?.id == owner else {
            completion(nil); return
          }
          let rows = targets.filter { incoming ? $0.connects(to: node, by: edge) : node.connects(to: $0, by: edge) }
          completion(Snapshot(query: self, root: node, rows: rows, capped: targets.count == 100))
        }
      }
    }
  }
}

private struct KnowledgeGraphBrowser: View {
  @EnvironmentObject var store: WorkspaceStore
  let roots: [KnowledgeNode]
  @State private var query = KnowledgeGraphQuery()
  @State private var snapshot: KnowledgeGraphQuery.Snapshot?
  @State private var offset = 0
  @State private var pending: UUID?
  @State private var error = ""

  private func read(_ start: Int? = nil) {
    let token = UUID(), requested = query
    pending = token
    error = ""
    requested.read(store) { result in
      guard pending == token, query == requested else { return }
      pending = nil
      guard let result, start.map({ result.canContinue(from: snapshot, at: $0) }) ?? true else {
        snapshot = nil
        error = start != nil ? appText("knowledge.relationships_changed_re_07a6500fb") : appText("knowledge.query_made_da7403659")
        return
      }
      snapshot = result
      offset = start ?? 0
    }
  }

  var body: some View {
    DisclosureGroup(appText("knowledge.relationship_diagram_87f30c43f")) {
      VStack(alignment: .leading, spacing: 10) {
        HStack {
          TextField(appText("knowledge.root_id_2a2b64f74"), text: $query.root).accessibilityIdentifier("knowledge.graph.root")
          Menu(appText("knowledge.select_list_8d87fc582")) {
            ForEach(roots.filter { $0.owner == store.currentIdentity?.id && $0.state == "active" }) { node in
              Button { query.root = node.id } label: { Text(verbatim: node.id) }
            }
          }.disabled(roots.isEmpty)
        }
        HStack {
          TextField(appText("knowledge.side_type_0c38902f8"), text: $query.edge).accessibilityIdentifier("knowledge.graph.edge")
          Menu(appText("knowledge.common_relationships_9354f0cda")) {
            Button(appText("knowledge.document_which_c9e113807")) { query.edge = "partOf" }
            Button(appText("knowledge.evidence_origin_c1ef66481")) { query.edge = "derivedFrom" }
            Button(appText("knowledge.relevant_nodes_ed3ccba86")) { query.edge = "related" }
          }
          Picker(appText("knowledge.direction_1121471a0"), selection: $query.incoming) {
            Text(appText("knowledge.out_07e6faaff")).tag(false)
            Text(appText("knowledge.step_aside_8e11597fd")).tag(true)
          }.pickerStyle(.segmented).fixedSize()
        }
        HStack {
          Stepper(appText("knowledge.per_page_d0c795579", "\(query.limit)"), value: $query.limit, in: 1...100)
          Spacer()
          Button(appText("knowledge.question_bcd6771e0")) { read() }.disabled(!query.valid || pending != nil)
            .accessibilityIdentifier("knowledge.graph.search")
        }
        if !error.isEmpty { Text(error).foregroundStyle(.red) }
        if let result = snapshot, result.query == query {
          Text(verbatim: result.root.summary).font(.headline).textSelection(.enabled)
          if result.capped { Text(appText("knowledge.service_return_ceiling_0ee958c48")).foregroundStyle(.secondary) }
          if result.rows.isEmpty { Text(appText("knowledge.there_matching_neighbors_d2741c7e5")) }
          ForEach(result.page(offset)) { row in
            Button { query.root = row.id } label: { Text(verbatim: row.summary) }.buttonStyle(.link)
          }
          HStack {
            Button(appText("common.previous")) { read(offset - query.limit) }.disabled(offset == 0)
            Text(appText("knowledge.page_94289aa33", "\(offset / query.limit + 1)"))
            Button(appText("common.next")) { read(offset + query.limit) }.disabled(offset + query.limit >= result.rows.count)
          }.disabled(pending != nil)
        }
      }.padding(.vertical, 8)
    }
    .onChange(of: query) { _, _ in pending = nil; snapshot = nil; offset = 0; error = "" }
  }
}
