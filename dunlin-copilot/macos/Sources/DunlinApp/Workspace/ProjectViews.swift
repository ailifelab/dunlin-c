import AppKit
import SwiftUI

struct ProjectFilter: Equatable {
  var query = ""
  var policy: String?
  var model: String?
  var available: Bool?

  func matches(_ project: ProjectRecord) -> Bool {
    // 空模型 ID 表示跟随全局默认，只有 nil 表示不限模型。
    if let model, project.model != model { return false }
    if let policy, project.policy != policy { return false }
    if let available, project.available != available { return false }
    let term = query.trimmingCharacters(in: .whitespacesAndNewlines)
    return term.isEmpty || project.name.localizedCaseInsensitiveContains(term)
      || project.path.localizedCaseInsensitiveContains(term)
  }
}

struct ProjectsView: View {
  @EnvironmentObject var store: WorkspaceStore
  @State private var filter = ProjectFilter()
  var body: some View {
    let visible = store.projects.filter(filter.matches)
    VStack(alignment: .leading, spacing: 24) {
      HStack {
        VStack(alignment: .leading, spacing: 7) {
          Text(appText("project_views.project_60702e3cb")).font(.title.weight(.semibold))
          Text(appText("project_views.delete_folder_2755e827a")).foregroundStyle(.secondary)
        }
        Spacer()
        Button(action: store.addProject) { Label(appText("project_views.new_item_0e1a70403"), systemImage: "plus") }
          .buttonStyle(.borderedProminent).accessibilityIdentifier("projects.create").disabled(store.busy)
      }
      VStack(alignment: .leading, spacing: 10) {
        HStack {
          TextField(appText("project_views.search_project_name_c732fd5fa"), text: $filter.query).textFieldStyle(.roundedBorder)
            .help(appText("project_views.searches_name_path_b50b59860")).accessibilityIdentifier("projects.search")
          Text(appText("project_views.projects_b6e97f2ab", "\(visible.count)", "\(store.projects.count)")).foregroundStyle(.secondary)
          Button(appText("grant.clear_filter_657d9cbf4")) { filter = ProjectFilter() }.disabled(filter == ProjectFilter())
            .help(appText("project_views.emptys_search_word_595c8cea9")).accessibilityIdentifier("projects.reset")
        }
        LazyVGrid(columns: [GridItem(.adaptive(minimum: 165), spacing: 12)], alignment: .leading) {
          Picker(appText("project_views.tools_policy_348e4e0d9"), selection: $filter.policy) {
            Text(appText("project_views.all_tool_policies_27bf2aaa4")).tag(String?.none)
            Text(appText("project_views.operational_authorization_f2de589ce")).tag(Optional("ask"))
            Text(appText("project_views.read_only_file_tool_a35d64406")).tag(Optional("readOnly"))
            Text(appText("project_views.do_use_tools_0e9f66d55")).tag(Optional("noTools"))
          }.help(appText("project_views.filter_project_according_525849003")).accessibilityIdentifier("projects.policy")
          Picker(appText("settings.default_model_1e2933c6b"), selection: $filter.model) {
            Text(appText("project_views.all_default_models_32d0d74bc")).tag(String?.none)
            Text(appText("project_views.follow_global_defaults_804fede62")).tag(Optional(""))
            ForEach(modelIDs, id: \.self) { id in
              Text(modelTitle(id)).tag(Optional(id))
            }
          }.help(appText("project_views.filters_items_88d1cf8b4")).accessibilityIdentifier("projects.model")
          Picker(appText("project_views.directory_usability_c72bedefa"), selection: $filter.available) {
            Text(appText("project_views.all_directories_dcce9197d")).tag(Bool?.none)
            Text(appText("project_views.directory_available_dc7ff86dd")).tag(Optional(true))
            Text(appText("project_views.directory_available_2c44a2de8")).tag(Optional(false))
          }.help(appText("project_views.filters_according_last_c0191586a")).accessibilityIdentifier("projects.available")
        }.labelsHidden().pickerStyle(.menu)
      }
      if store.projects.isEmpty {
        ContentUnavailableView {
          Label(appText("project_views.project_yet_c1fe7fb67"), systemImage: "folder")
        } description: {
          Text(appText("project_views.select_local_folder_start_5c2942c83"))
        } actions: {
          Button(appText("project_views.new_item_0e1a70403"), action: store.addProject)
        }
      } else if visible.isEmpty {
        ContentUnavailableView {
          Label(appText("project_views.matching_items_found_4306af5ef"), systemImage: "magnifyingglass")
        } description: {
          Text(appText("project_views.try_another_project_name_path_d66fd96c7"))
        } actions: {
          Button(appText("project_views.clear_search_ee32f25f7")) { filter = ProjectFilter() }
        }
      } else {
        ScrollView {
          VStack(alignment: .leading, spacing: 24) {
            LazyVGrid(columns: [GridItem(.adaptive(minimum: 350), spacing: 18)], spacing: 18) {
              ForEach(visible) { project in
                VStack(alignment: .leading, spacing: 14) {
                  HStack {
                    Button { store.editProject(project) } label: {
                      Image(systemName: project.available ? "folder" : "folder.badge.questionmark")
                        .font(.title2).foregroundStyle(project.available ? Color.accentColor : .orange)
                    }.buttonStyle(.plain).help(appText("project_sidebar_header.item_properties_46a4a8d0e"))
                      .accessibilityLabel(appText("project_sidebar_header.item_properties_94e86bd5d") + project.name)
                      .accessibilityIdentifier("projects.settings." + project.id).disabled(store.busy)
                    Spacer()
                    Menu {
                      Button(appText("project_sidebar_header.item_properties_2ac8aa72c")) { store.editProject(project) }.disabled(store.busy)
                      Button(appText("project_sidebar_header.visit_ded07da9e")) {
                        NSWorkspace.shared.selectFile(nil, inFileViewerRootedAtPath: project.path)
                      }
                      Button(appText("project_sidebar_header.remove_item_22821855a")) { store.removeProject(project) }
                        .disabled(store.projectHasRunningChats(project.id))
                        .help(appText("project_views.checks_scope_c3d23116c"))
                    } label: {
                      Image(systemName: "ellipsis")
                    }.menuStyle(.borderlessButton).fixedSize()
                  }
                  Button {
                    store.openProject(project)
                  } label: {
                    VStack(alignment: .leading, spacing: 9) {
                      Text(project.name).font(.headline)
                      Text(project.path).font(.caption).foregroundStyle(.secondary).lineLimit(2)
                      Text(
                        project.available
                          ? appText("project_views.chat_sessions_files_de3ad9ce1", "\(project.chatCount)", "\(project.context.count)")
                          : appLabel(project.availability)
                      )
                      .font(.caption).foregroundStyle(project.available ? Color.secondary : .orange)
                      Label(appText("project_views.open_item_c565a6aa5"), systemImage: "arrow.right").labelStyle(.titleAndIcon)
                        .font(.callout.weight(.medium)).foregroundStyle(store.themeTint)
                    }.frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
                  }.buttonStyle(.plain).accessibilityIdentifier("projects.open.\(project.id)").disabled(!store.canBrowseProjects)
                }.padding(20).frame(maxWidth: .infinity, minHeight: 155, alignment: .topLeading)
                  .background(Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 13))
              }
            }
            VStack(alignment: .leading, spacing: 8) {
              Text(appText("project_views.new_items_starting_folder_425ebda80")).font(.headline)
              Text(appText("project_views.project_instructions_41269928d"))
              Text(appText("project_views.keep_archive_d89b2d6cc"))
            }
            .font(.callout).foregroundStyle(.secondary).padding(20)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(.quaternary.opacity(0.45), in: RoundedRectangle(cornerRadius: 12))
          }
        }
      }
      Spacer(minLength: 0)
    }.padding(32)
      .onChange(of: store.identityEpoch) { filter = ProjectFilter() }
  }
  private var modelIDs: [String] {
    var ids = Set(store.projects.map(\.model))
    if let selected = filter.model { ids.insert(selected) }
    return ids.filter { !$0.isEmpty }.sorted()
  }

  private func modelTitle(_ id: String) -> String {
    guard let profile = store.profiles.first(where: { $0.id == id }) else { return appText("project_views.unconfigured_0d9590b0a", "\(id)") }
    return "\(profile.name) · \(id)"
  }
}
struct ProjectHomeView: View {
  @EnvironmentObject var store: WorkspaceStore
  let project: ProjectRecord
  @State private var showingFiles = false
  @State private var chatBatch: ChatBatchScope?
  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 26) {
        HStack {
          VStack(alignment: .leading, spacing: 10) {
            Text(project.name).font(.title.weight(.semibold))
            Text(project.path).font(.callout).foregroundStyle(.secondary).textSelection(.enabled)
          }
          Spacer()
          Button(appText("project_views.item_settings_a2923487e")) { store.editProject(project) }.accessibilityIdentifier(
            "project.properties").disabled(store.busy)
          Button(appText("common.new_chat")) { store.newChat(workspace: project.path) }.buttonStyle(.borderedProminent)
            .disabled(!project.available || !store.canBrowseProjects || store.projectHasRunningChats(project.id))
            .accessibilityIdentifier("project.home.newChat")
        }
        if !project.available {
          unavailableProject
          Text(appText("project_views.saved_chats_6229558cf")).font(.title2.weight(.semibold))
          chatsContent
          Text(appText("project_views.replace_another_directory_6c4070851"))
            .font(.caption).foregroundStyle(.secondary)
        } else {
          HStack(spacing: 16) {
            Label(appText("project_views.directory_accessible_ca0d177db"), systemImage: "checkmark.circle")
              .foregroundStyle(.green)
            Label(
              project.policy == "readOnly"
                ? appText("project_views.read_only_tool_ab4555f8d") : project.policy == "noTools" ? appText("project_views.do_use_tools_0e9f66d55") : appText("project_views.editable_executable_f2593744f"),
              systemImage: "lock.shield"
            ).foregroundStyle(.secondary)
          }.font(.callout)
          HStack(spacing: 24) {
            tab(appText("common.chat"), page: "chats")
            tab(appText("project_views.context_d066a43c4", "\(project.context.count)"), page: "context")
            Spacer()
          }.overlay(alignment: .bottom) { Divider() }
          if store.projectPage == "context" { contextContent } else { chatsContent }
        }
      }.padding(32)
    }.accessibilityIdentifier("project.home")
      .onChange(of: project.id) { _, _ in showingFiles = false; chatBatch = nil }
      .onChange(of: store.identityEpoch) { _, _ in chatBatch = nil }
      .sheet(item: $chatBatch) { scope in ChatBatchView(scope: scope) }
  }
  private var unavailableProject: some View {
    let replaced = ["native.workspace_10ffe5a9c", "native.chat_workspace_e446e5985"]
      .contains(appSourceKey(project.availability) ?? "")
    return HStack(alignment: .center, spacing: 24) {
      VStack(alignment: .leading, spacing: 8) {
        Label(replaced ? appText("project_views.project_folder_replaced_4d64865f4") : appText("project_views.project_folder_not_found_0138b9aa4"),
              systemImage: "exclamationmark.triangle").font(.headline)
        Text(replaced
             ? appText("project_views.folder_item_record_36cc4e604") : appText("project_views.could_disk_851fc9696"))
        Text(appText("project_views.still_read_saved_chats_946c049b2"))
      }
      .font(.callout)
      Spacer()
      VStack(spacing: 10) {
        Button(appText("project_views.reselect_folder_90f2cb847")) { store.chooseProjectDefaultFolder(project) }.disabled(store.busy)
        Button(appText("project_views.retry_access_075da55fe"), action: store.reloadProjects)
      }
    }
    .padding(20).frame(maxWidth: .infinity, alignment: .leading)
    .background(Color.orange.opacity(0.10), in: RoundedRectangle(cornerRadius: 12))
    .accessibilityIdentifier("project.unavailable")
  }

  private func tab(_ title: String, page: String) -> some View {
    Button {
      store.projectPage = page
      if page == "context" { store.reloadProjectReferences(project) }
    } label: {
      Text(title).fontWeight(store.projectPage == page ? .semibold : .regular)
        .foregroundStyle(store.projectPage == page ? Color.accentColor : Color.secondary)
        .padding(.vertical, 14).overlay(alignment: .bottom) {
          if store.projectPage == page { Rectangle().fill(Color.accentColor).frame(height: 2) }
        }
    }.buttonStyle(.plain).accessibilityIdentifier("project.tab.\(page)")
  }
  private var chatsContent: some View {
    VStack(alignment: .leading, spacing: 18) {
      let chats = store.chats.filter { $0.project == project.id && !$0.archived }
      if !chats.isEmpty {
        HStack {
          Text(appText("chat_batch.total", "\(chats.count)")).foregroundStyle(.secondary)
          Spacer()
          Button {
            chatBatch = ChatBatchScope(epoch: store.identityEpoch, project: project.id, initial: nil)
          } label: {
            Label(appText("chat_batch.manage"), systemImage: "checklist")
          }
          .accessibilityIdentifier("project.manageChats")
          .disabled(store.workspaceTransitioning || !store.chatCatalogLoaded)
        }
      }
      if chats.isEmpty {
        ContentUnavailableView(
          appText("project_views.item_chat_yet_b7f7efc6e"), systemImage: "bubble.left.and.bubble.right",
          description: Text(appText("project_views.creates_new_chat_deal_0e512fd4d")))
      }
      ForEach(chats) { chat in
        HStack(spacing: 14) {
          Button {
            store.openChat(chat.id)
          } label: {
            VStack(alignment: .leading, spacing: 10) {
              Label(chat.title, systemImage: chat.pinned ? "pin" : "bubble.left")
                .font(.headline.weight(.medium))
              Text(
                "\(store.profiles.first(where: {$0.id == chat.model})?.name ?? appText("project_views.follow_default_model_b1eff27ce")) · \(chat.statusLabel)"
              )
              .font(.caption).foregroundStyle(.secondary)
            }.frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
          }.buttonStyle(.plain).accessibilityIdentifier("project.chat.\(chat.id)")
          if let updated = chat.updated, updated > 0 {
            Text(Date(timeIntervalSince1970: Double(updated)), style: .relative).font(.caption)
              .foregroundStyle(.secondary)
          }
          Menu {
            Button(appText("catalog.rename_ec4cd05f5")) { store.renameChat(chat) }
            Button(chat.pinned ? appText("project_views.untop_c92179b74") : appText("project_views.top_173f88d28")) {
              store.updateChat(chat, field: "pinned", value: !chat.pinned)
            }
            Menu(appText("project_views.move_0bee1672c")) {
              Button(appText("agent_collaboration.normal_chat_3a7d27ba0")) { store.updateChat(chat, field: "project", value: "") }
              ForEach(store.projects.filter { $0.id != project.id }) { destination in
                Button(destination.name) {
                  store.updateChat(chat, field: "project", value: destination.id)
                }
              }
            }
            Button(appText("project_views.archive_5292ab1a3")) { store.updateChat(chat, field: "archived", value: true) }
            Button(appText("project_views.delete_chat_159f97e25"), role: .destructive) { store.removeChat(chat) }
          } label: {
            Image(systemName: "ellipsis")
          }.menuStyle(.borderlessButton).fixedSize()
        }.padding(24).frame(minHeight: 92)
          .background(Color.primary.opacity(0.03), in: RoundedRectangle(cornerRadius: 12))
      }
      if !project.instructions.isEmpty {
        Text(appText("project_views.project_command_enabled_8d8eecfb2")).font(.caption).foregroundStyle(.secondary).padding(
          .top, 24)
      }
    }
  }
  private var contextContent: some View {
    VStack(alignment: .leading, spacing: 22) {
      HStack {
        Text(appText("project_views.project_context_a1d0d4ae8")).font(.title2.weight(.semibold))
        Spacer()
        Button {
          showingFiles.toggle()
          store.listProjectFiles(project.id, path: "")
        } label: {
          Label(appText("project_views.add_item_file_efcb2d62e"), systemImage: "plus")
        }
        .disabled(!project.available || store.busy).accessibilityIdentifier("project.context.add")
        Button {
          store.reloadProjectReferences(project)
        } label: {
          Image(systemName: "arrow.clockwise")
        }
        .help(appText("project_views.check_file_version_939bed87d")).accessibilityIdentifier("project.context.refresh")
      }
      VStack(alignment: .leading, spacing: 10) {
        Text(appText("project_views.new_chat_lists_26c0d3885"))
        Text(appText("project_views.read_send_only_after_7ee0050db"))
      }.font(.callout).foregroundStyle(.secondary).padding(20).frame(
        maxWidth: .infinity, alignment: .leading
      )
      .background(Color.accentColor.opacity(0.05), in: RoundedRectangle(cornerRadius: 12))
      if project.context.isEmpty { Text(appText("project_views.fixed_information_available_54443bc5d")).foregroundStyle(.secondary) }
      ForEach(project.context, id: \.self) { path in
        let row = store.projectReferences.first { $0.path == path }
        HStack(spacing: 18) {
          VStack(alignment: .leading, spacing: 10) {
            Label(path, systemImage: "doc.text").font(.headline)
            Text(row?.message ?? appText("project_views.checking_file_version_a49df2dfa")).font(.caption)
              .foregroundStyle(
                row?.state == "changed" || row?.state == "unavailable"
                  ? Color.orange : Color.secondary)
          }.frame(maxWidth: .infinity, alignment: .leading)
          Button(appText("data_settings.preview_13d61fea9")) { store.readProjectDocument(project, path: path) }.disabled(
            row?.currentSHA == nil)
          if row?.state == "changed" || row?.state == "unverified" {
            Button(appText("project_views.confirm_version_78b880c96")) { store.acknowledgeProjectReference(project, path: path) }
              .disabled(
                store.busy || store.referencePreviews[path]?.sha256 != row?.currentSHA || row?.currentSHA == nil)
          }
          Button(appText("project_views.remove_reference_0f7f6afb9")) { store.unpinContext(project, path: path) }.disabled(store.busy)
        }.padding(22).frame(minHeight: 100)
          .background(Color.primary.opacity(0.03), in: RoundedRectangle(cornerRadius: 12))
      }
      if showingFiles { filesBrowser.disabled(store.busy) }
      Text(appText("project_views.information_reference_b24cf3366")).font(.caption).foregroundStyle(.secondary)
      Button(appText("project_views.unk_return_item_chat_7a1835252")) { store.projectPage = "chats" }.buttonStyle(.plain)
    }
    // 分组标识只属于容器，避免 SwiftUI 把添加、刷新等子控件标成同一项。
    .accessibilityElement(children: .contain)
    .accessibilityIdentifier("project.context")
  }
  private var filesBrowser: some View {
    GroupBox {
      VStack(alignment: .leading, spacing: 12) {
        HStack {
          Label(store.fileDirectory.isEmpty ? appText("project_views.project_documents_07e577ff8") : store.fileDirectory, systemImage: "folder")
          Spacer()
          if !store.fileDirectory.isEmpty {
            Button(appText("project_views.upper_8e7847be6")) {
              store.listProjectFiles(
                project.id,
                path: store.fileDirectory.split(separator: "/").dropLast().joined(separator: "/"))
            }
          }
          Button {
            store.listProjectFiles(project.id, path: store.fileDirectory)
          } label: {
            Image(systemName: "arrow.clockwise")
          }
        }
        Divider()
        if store.projectFiles.isEmpty { Text(appText("project_views.folder_empty_38a6dc082")).foregroundStyle(.secondary) }
        ForEach(store.projectFiles) { file in
          HStack {
            Button {
              if file.directory {
                store.listProjectFiles(project.id, path: file.path)
              } else {
                store.readProjectDocument(project, path: file.path)
              }
            } label: {
              Label(file.name, systemImage: file.directory ? "folder" : "doc.text")
            }
            .buttonStyle(.plain).frame(maxWidth: .infinity, alignment: .leading)
            if !file.directory {
              Text(ByteCountFormatter.string(fromByteCount: file.size, countStyle: .file)).font(
                .caption
              ).foregroundStyle(.secondary)
              Button(project.context.contains(file.path) ? appText("project_views.fixed_317c1a85e") : appText("project_views.fixed_information_1fa2654b1")) {
                store.pinContext(project, path: file.path)
              }
              .disabled(project.context.contains(file.path))
            }
          }.padding(.vertical, 5)
        }
        Text(appText("project_views.reads_directory_maximum_cb142f30a")).font(.caption).foregroundStyle(.secondary)
      }.padding(12)
    }.disabled(!project.available)
  }
}
struct ProjectEditor: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  @Environment(\.openSettings) private var openSettings
  let embedded: Bool
  @State private var draft: ProjectRecord
  @State private var relink = false
  @State private var section = "basic"
  @State private var ownerEpoch: Int64?
  init(project: ProjectRecord, embedded: Bool = false) {
    _draft = State(initialValue: project)
    self.embedded = embedded
  }
  var body: some View {
    Group {
      if embedded {
        content.padding(32).frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
      } else {
        content.padding(28).frame(width: 740, height: 660)
      }
    }.disabled(store.projectSaving || store.busy).onAppear { ownerEpoch = store.identityEpoch }
  }
  private var content: some View {
    VStack(alignment: .leading, spacing: 20) {
      Text(draft.revision == 0 ? appText("project_views.new_item_0e1a70403") : appText("project_sidebar_header.item_properties_46a4a8d0e")).font(.title2.weight(.semibold))
      if draft.revision == 0 {
        Text(appText("project_views.we_ll_put_chats_20264fe66")).font(.callout).foregroundStyle(.secondary)
      }
      if draft.revision > 0 {
        Picker(appText("project_views.configure_148d195e2"), selection: $section) {
          Text(appText("project_views.basic_information_e8df05872")).tag("basic")
          Text(appText("settings.skills")).tag("Skills")
          Text(appText("project_views.collaboration_authority_56da1e9f5")).tag("collaboration")
        }.pickerStyle(.segmented).labelsHidden().accessibilityIdentifier("project.properties.tab")
      }
      if section == "basic" {
        ScrollView {
          VStack(alignment: .leading, spacing: 24) {
            field(appText("project_views.project_name_867698fb7")) {
              TextField(appText("project_views.project_name_867698fb7"), text: $draft.name).accessibilityIdentifier("project.name")
            }
            field(appText("project_views.local_folders_ff2af2563")) {
              HStack {
                TextField(appText("provider_configuration.selected_c5768ca97"), text: $draft.path).accessibilityIdentifier("project.path")
                Button(appText("project_views.select_folder_93e76151b"), action: selectFolder).accessibilityIdentifier(
                  "project.chooseFolder")
              }
            }
            Text(appText("project_views.folders_need_separated_c25adad7a")).font(.caption).foregroundStyle(.secondary)
            if draft.revision > 0 {
              // 长译文和模型名会挤压另一侧的选择器。按两列的理想宽度决定是否改为上下排列。
              ViewThatFits(in: .horizontal) {
                HStack(alignment: .top, spacing: 24) {
                  projectModelField
                  projectPolicyField
                }
                VStack(alignment: .leading, spacing: 24) {
                  projectModelField
                  projectPolicyField
                }
              }
            } else {
              projectModelField
            }
            field(appText("project_views.project_directive_74403f2cd", "\(draft.revision == 0 ? appText("project_views.optional_3d5c3c3db") : "")")) {
              TextEditor(text: $draft.instructions).font(.body).frame(
                minHeight: 110, idealHeight: 160
              )
              .padding(8).background(
                Color(nsColor: .textBackgroundColor), in: RoundedRectangle(cornerRadius: 10)
              )
              .accessibilityIdentifier("project.instructions")
            }
            Text(draft.revision == 0 ? appText("project_views.only_create_connections_copy_a45b9d570") : appText("project_views.effective_next_round_7052064fd"))
              .font(.caption).foregroundStyle(.secondary)
          }.textFieldStyle(.roundedBorder).controlSize(.large).padding(.vertical, 8)
        }
      } else if section == "Skills" {
        ScrollView { SkillsView(scope: "project", scopeID: draft.id) }
      } else {
        VStack(alignment: .leading, spacing: 22) {
          GroupBox(appText("project_views.document_synergy_2e42fb931")) {
            Text(appText("project_views.item_chats_share_folder_528db03f1"))
              .frame(maxWidth: .infinity, alignment: .leading).padding(16)
          }
          GroupBox(appText("project_views.orders_authorizations_9823d9cba")) {
            VStack(alignment: .leading, spacing: 14) {
              Text(appText("project_views.tool_strategy_determined_fb11b0dd5"))
              Button(appText("project_views.view_authorized_records_12884d168")) {
                store.showSettings("授权记录", using: openSettings)
              }
            }.frame(maxWidth: .infinity, alignment: .leading).padding(16)
          }
          Spacer()
        }
      }
      if !store.projectEditorError.isEmpty {
        Text(store.projectEditorError).foregroundStyle(.red).textSelection(.enabled)
          .accessibilityIdentifier("project.error")
      }
      HStack {
        if draft.revision > 0 {
          Button(appText("project_sidebar_header.remove_item_22821855a")) {
            guard ownerEpoch == store.identityEpoch else { return }
            store.removeProject(draft)
          }.help(appText("project_views.checks_saved_items_select_901523bb5"))
            .accessibilityIdentifier("project.settings.remove")
            .disabled(ownerEpoch != store.identityEpoch || store.workspaceTransitioning || store.projectSaving)
        }
        Spacer()
        Button(appText("common.cancel"), action: close).accessibilityIdentifier("project.settings.cancel")
        Button(draft.revision == 0 ? appText("project_views.create_item_43d7d2b51") : appText("project_views.save_changes_ecf0ea011")) {
          guard ownerEpoch == store.identityEpoch else { return }
          draft.name = draft.name.trimmingCharacters(in: .whitespacesAndNewlines)
          store.saveProject(draft, relink: relink)
        }.buttonStyle(.borderedProminent).disabled(draft.name.isEmpty || draft.path.isEmpty)
          .accessibilityIdentifier("project.save")
      }
      if embedded {
        Button(appText("project_views.fixed_data_f4dc1c303", "\(draft.context.count)")) {
          close()
          store.projectPage = "context"
          if let current = store.currentProject { store.reloadProjectReferences(current) }
        }.buttonStyle(.plain).foregroundStyle(.secondary)
      }
    }
  }
  private var projectModelField: some View {
    field(appText("settings.default_model_1e2933c6b")) {
      Picker(appText("settings.default_model_1e2933c6b"), selection: $draft.model) {
        Text(appText("project_views.follow_global_defaults_804fede62")).tag("")
        ForEach(store.profiles) { Text($0.name).tag($0.id) }
      }.labelsHidden().accessibilityIdentifier("project.defaultModel")
    }
  }
  private var projectPolicyField: some View {
    field(appText("project_views.tools_policy_348e4e0d9")) {
      Picker(appText("project_views.tools_policy_348e4e0d9"), selection: $draft.policy) {
        Text(appText("project_views.edit_command_per_f770fe37d")).tag("ask")
        Text(appText("project_views.read_only_file_tool_a35d64406")).tag("readOnly")
        Text(appText("project_views.do_use_tools_0e9f66d55")).tag("noTools")
      }.labelsHidden().accessibilityIdentifier("project.policy")
    }
  }
  private func field<Content: View>(_ title: String, @ViewBuilder content: () -> Content)
    -> some View
  {
    VStack(alignment: .leading, spacing: 10) {
      Text(title).font(.callout).foregroundStyle(.secondary)
      content().frame(maxWidth: .infinity, alignment: .leading)
    }.frame(maxWidth: .infinity, alignment: .leading)
  }
  private func close() {
    if embedded {
      guard ownerEpoch == store.identityEpoch else { return }
      store.editingProject = nil
      store.route = "project"
    } else {
      dismiss()
    }
  }
  private func selectFolder() {
    let panel = NSOpenPanel()
    panel.canChooseFiles = false
    panel.canChooseDirectories = true
    panel.canCreateDirectories = true
    panel.prompt = appText("project_views.select_item_folder_f91460668")
    guard panel.runModal() == .OK, let url = panel.url?.resolvingSymlinksInPath() else { return }
    draft.path = url.path
    relink = true
    if draft.name.isEmpty { draft.name = url.lastPathComponent }
    draft.bookmark = (try? url.bookmarkData(options: .minimalBookmark).base64EncodedString()) ?? ""
  }
}
struct ProjectDocumentView: View {
  let document: ProjectDocument
  @Environment(\.dismiss) private var dismiss
  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      HStack {
        Label(document.path, systemImage: "doc.text").font(.headline)
        Spacer()
        SheetDismissButton(appText("common.done"), dismiss: dismiss)
      }
      ScrollView([.horizontal, .vertical]) {
        Text(document.text).font(.system(.body, design: .monospaced)).textSelection(.enabled)
          .frame(maxWidth: .infinity, alignment: .topLeading).padding()
      }
      Text("SHA-256 · \(document.sha256)").font(.caption2.monospaced()).foregroundStyle(.secondary)
        .textSelection(.enabled)
    }.padding(24).frame(width: 820, height: 600)
  }
}


struct ChatCleanupPreview: Decodable, Equatable {
  let exclusiveBytes: Int64
  let messages, memories, preservable: Int
  let canDelete, stoppedSchedule, stoppedTurn: Bool?
  var canConfirmDeletion: Bool { canDelete == true || stoppedSchedule == true || stoppedTurn == true }
  let review: String?
}

struct ChatCleanupView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let chat: Chat
  @State private var preview: ChatCleanupPreview?
  @State private var ownerEpoch: Int64?
  @State private var keepMemories = false
  @State private var feedback = ""
  @State private var working = false

  var body: some View {
    VStack(alignment: .leading, spacing: 18) {
      Text(appText("project_views.delete_chat_clear_50802b42b")).font(.title2.weight(.semibold))
      Text("「"+chat.title+"」"+(store.projects.first { $0.id == chat.project }.map { " · "+$0.name } ?? ""))
        .foregroundStyle(.secondary)
      if store.isChatRunning(chat.id) {
        Label(appText("project_views.chat_still_running_e60e360ef"),systemImage:"hourglass")
          .foregroundStyle(.orange)
      } else if preview?.stoppedSchedule == true {
        Text(appText("project_views.schedule_chat_3b75e426f"))
          .foregroundStyle(.orange)
      } else if preview?.stoppedTurn == true {
        Text(appText("project_views.round_stopped_1b622ac4a")).foregroundStyle(.orange)
      } else if preview?.canDelete == false {
        Text(appText("project_views.chat_still_f26cfd9e5")).foregroundStyle(.orange)
      }
      VStack(alignment: .leading, spacing: 12) {
        Label(appText("project_views.chat_messages_search_index_7292a08fe"), systemImage:"text.bubble")
        Label(appText("project_views.exclusive_attachments_drafts_d_fcc9610c5"), systemImage:"paperclip")
        Label(appText("project_views.memory_chat_cff837caa"), systemImage:"person.crop.circle")
        if let preview,preview.preservable > 0 {
          Toggle(appText("project_views.keep_global_project_memories_efc9198b0", "\(preview.preservable)"),isOn:$keepMemories)
            .toggleStyle(.checkbox)
        }
      }.padding(16).frame(maxWidth:.infinity,alignment:.leading).background(store.themeSurface,in:RoundedRectangle(cornerRadius:10))
      if let preview {
        Text(appText("chat.cleanup_estimate", ByteCountFormatter.string(fromByteCount:preview.exclusiveBytes,countStyle:.file))).font(.headline)
        Text(appText("project_views.messages_source_memories_54eaf4c0d", "\(preview.messages)", "\(preview.memories)"))
          .font(.callout).foregroundStyle(.secondary)
      } else if feedback.isEmpty {ProgressView(appText("project_views.calculating_proprietary_data_3f0bebfc4")).controlSize(.small)}
      Text(appText("project_views.effects_project_a96335343"))
        .font(.callout).foregroundStyle(.secondary)
      if !feedback.isEmpty {Text(feedback).foregroundStyle(.red)}
      HStack {
        if preview == nil && !feedback.isEmpty {Button(appText("project_views.recalculations_99a713a13"),action:load)}
        Spacer()
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss).keyboardShortcut(.cancelAction)
        Button(appText("project_views.delete_clear_566166daf"),role:.destructive){
          guard ownerEpoch == store.identityEpoch, let preview, let review = preview.review,
                preview.canConfirmDeletion else { return }
          working=true
          store.deleteReviewedChats([chat],preserveMemories:keepMemories,reviews:[chat.id:review],
                                    stoppedSchedule:preview.stoppedSchedule == true, stoppedTurn:preview.stoppedTurn == true){count in
            working=false
            if count==1 {dismiss()} else {
              self.preview=nil
              feedback=appText("project_views.chat_status_changed_196270f36")
            }
          }
        }.disabled(ownerEpoch != store.identityEpoch || preview?.review == nil ||
          preview?.canConfirmDeletion != true || store.isChatRunning(chat.id))
          .accessibilityIdentifier("chat.cleanup.confirm")
      }.disabled(working)
    }.padding(28).frame(width:590).interactiveDismissDisabled(working).onAppear(perform:load)
      .onChange(of:store.identityEpoch){_,_ in dismiss()}
  }

  private func load(){
    feedback=""
    ownerEpoch=store.identityEpoch
    keepMemories=false
    store.workspaceRequest(["op":"chats.cleanup.preview","id":chat.id,"review":true],as:ChatCleanupPreview.self){reply in
      preview=reply.data
      if !reply.ok || preview?.review == nil {preview=nil;feedback=appText("project_views.couldnt_calculate_data_used_only_822fd5eee")}
    }
  }
}
