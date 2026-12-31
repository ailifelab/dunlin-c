import AppKit
import SwiftUI

struct ChatWorkspaceReview: Decodable, Identifiable {
  var id: String { chat + ":" + String(bindingRevision) + ":" + String(projectRevision) + ":" + historyHash + ":" + path + ":" + device + ":" + inode }
  let chat: String
  let path: String
  let device: String
  let inode: String
  let currentPath: String
  let currentDevice: String
  let currentInode: String
  let project: String
  let bindingRevision: Int64
  let projectRevision: Int64
  let historyHash: String
  let messageCount: Int
  let canApply: Bool
  let reason: String
}

extension WorkspaceStore {
  var canChooseChatWorkspace: Bool {
    !busy && !creatingChat && !switchingModel && !workspaceTransitioning && !attachmentInteraction
      && selectedChat?.active == false
  }

  func chooseChatWorkspace() {
    guard canChooseChatWorkspace, let chat = selectedChat else { return }
    let epoch = identityEpoch
    let panel = NSOpenPanel()
    panel.canChooseFiles = false
    panel.canChooseDirectories = true
    panel.canCreateDirectories = true
    panel.prompt = appText("chat_workspace.select_chat_workspace_a5139c7e1")
    panel.message = appText("chat_workspace.select_directory_chat_2f0d7097a")
    if chat.workspaceAvailable == true, !chat.workspace.isEmpty {
      panel.directoryURL = URL(fileURLWithPath: chat.workspace, isDirectory: true)
    }
    guard panel.runModal() == .OK, let url = panel.url, identityEpoch == epoch else { return }
    previewChatWorkspace(chat: chat.id, path: url.resolvingSymlinksInPath().path)
  }
  func clearChatWorkspace() {
    guard canChooseChatWorkspace, let chat = selectedChat, chat.project.isEmpty,
      !chat.workspace.isEmpty else { return }
    previewChatWorkspace(chat: chat.id, path: "")
  }
  func previewChatWorkspace(chat: String, path: String) {
    guard !busy, !creatingChat, !switchingModel, !workspacePlanning, !workspaceSaving,
      selected == chat else { return }
    workspacePlanning = true
    workspaceReviewError = ""
    workspaceRequest(["op": "chats.workspace.preview", "chat": chat, "path": path], as: ChatWorkspaceReview.self) { result in
      self.workspacePlanning = false
      guard self.selected == chat else { return }
      if result.ok, let review = result.data {
        self.workspaceReview = review
      } else {
        let message = self.workspaceBindingError(result.error)
        self.workspaceReviewError = message
        if self.workspaceReview == nil { self.error = message }
      }
    }
  }
  func cancelChatWorkspaceReview() {
    guard !workspaceSaving, !workspacePlanning else { return }
    workspaceReview = nil
    workspaceReviewError = ""
  }
  func applyChatWorkspace(_ review: ChatWorkspaceReview) {
    guard !busy, !workspacePlanning, !workspaceSaving, selected == review.chat,
      workspaceReview?.id == review.id, review.canApply else { return }
    workspaceSaving = true
    workspaceReviewError = ""
    let body: [String: Any] = [
      "op": "chats.workspace.apply", "chat": review.chat, "path": review.path,
      "device": review.device, "inode": review.inode, "project": review.project,
      "bindingRevision": review.bindingRevision, "projectRevision": review.projectRevision,
      "historyHash": review.historyHash,
    ]
    workspaceRequest(body, as: ChatWorkspaceReview.self) { result in
      self.workspaceSaving = false
      guard self.selected == review.chat else { return }
      if result.ok {
        self.workspaceReview = nil
        self.workspaceReviewError = ""
        self.invalidateProjectContent()
        self.reload()
        self.reloadProjects()
      } else {
        self.workspaceReviewError = self.workspaceBindingError(result.error)
      }
    }
  }
  private func workspaceBindingError(_ code: String?) -> String {
    switch code {
    case "active_checkpoint": return appText("chat_workspace.chat_still_3767528a0")
    case "workspace_review_stale": return appText("chat_workspace.chats_directories_item_propert_8c6d84d02")
    case "invalid_workspace_path": return appText("chat_workspace.directory_accessible_3309797fa")
    case "project_workspace_required": return appText("chat_workspace.project_chats_require_workspac_1089e1444")
    case "invalid_workspace_checkpoint_or_binding": return appText("chat_workspace.chat_workspaces_original_recor_9ec2e8a81")
    default: return appText("chat_workspace.couldnt_change_chat_workspace_e24ea7695") + (code ?? appText("chat_workspace.local_storage_error_2fccea00f"))
    }
  }
}

struct ChatWorkspaceView: View {
  @EnvironmentObject var store: WorkspaceStore
  let review: ChatWorkspaceReview
  private var operationTitle: String {
    if review.path.isEmpty { return appText("chat_workspace.clear_working_area_5087f4c1b") }
    return review.currentPath.isEmpty ? appText("chat_workspace.set_working_area_5a8f53468") : appText("chat_workspace.reconnect_chat_workspace_6b07ff169")
  }
  var body: some View {
    VStack(alignment: .leading, spacing: 24) {
      Text(operationTitle).font(.title.weight(.semibold))
      Text(review.path.isEmpty ? appText("chat_workspace.still_chat_after_bc3aca0b8") :
        appText("chat_workspace.directory_used_051f9d868"))
        .font(.callout).foregroundStyle(.secondary)
      VStack(alignment: .leading, spacing: 18) {
        folder(appText("chat_workspace.chat_workspace_9ee0048f1"), path: review.currentPath)
        Divider()
        folder(appText("chat_workspace.new_workspace_321ec9bb6"), path: review.path)
      }.padding(20).background(Color(nsColor: .textBackgroundColor), in: RoundedRectangle(cornerRadius: 12))
      VStack(alignment: .leading, spacing: 12) {
        Label(review.canApply ? appText("chat_workspace.we_confirm_change_5ae75fa9b") : appText("chat_workspace.process_unfinished_rounds_firs_d1db9ad0d"),
              systemImage: review.canApply ? "checkmark.circle" : "exclamationmark.triangle")
          .font(.headline)
        Text(appText("chat_workspace.original_records_implemented_o_60e17fd71", "\(review.messageCount)"))
        Text(appText("chat_workspace.do_copy_files_140f411fc"))
      }.font(.callout).foregroundStyle(review.canApply ? Color.accentColor : .orange)
        .padding(20).frame(maxWidth: .infinity, alignment: .leading)
        .background(Color.accentColor.opacity(0.06), in: RoundedRectangle(cornerRadius: 12))
      if !store.workspaceReviewError.isEmpty {
        Text(store.workspaceReviewError).font(.callout).foregroundStyle(.red).textSelection(.enabled)
          .accessibilityIdentifier("workspace.review.error")
      }
      HStack {
        Button(appText("model_switch.recheck_c25fb86b1")) { store.previewChatWorkspace(chat: review.chat, path: review.path) }
        Spacer()
        Button(appText("common.cancel"), action: store.cancelChatWorkspaceReview).keyboardShortcut(.cancelAction)
        Button(store.workspaceSaving ? appText("remote_hosts_settings.saving_6bdb44350") : operationTitle) { store.applyChatWorkspace(review) }
          .buttonStyle(.borderedProminent).disabled(!review.canApply).keyboardShortcut(.defaultAction)
          .accessibilityIdentifier("workspace.review.apply")
      }.disabled(store.workspaceSaving || store.workspacePlanning)
    }.padding(32).frame(width: 740).interactiveDismissDisabled(store.workspaceSaving || store.workspacePlanning)
      .accessibilityElement(children: .contain).accessibilityIdentifier("workspace.review")
  }
  private func folder(_ title: String, path: String) -> some View {
    VStack(alignment: .leading, spacing: 8) {
      Text(title).font(.caption).foregroundStyle(.secondary)
      Label(path.isEmpty ? appText("chat_workspace.no_workspace_selected_ed50070ec") : path, systemImage: "folder").font(.callout).textSelection(.enabled)
    }
  }
}
