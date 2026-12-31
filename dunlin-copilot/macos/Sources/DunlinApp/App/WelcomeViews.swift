import SwiftUI

struct FirstLaunchView: View {
  @EnvironmentObject var store: WorkspaceStore
  @Environment(\.openSettings) private var openSettings
  var body: some View {
    VStack(spacing: 0) {
      Spacer(minLength: 30)
      Text("Dunlin Copilot").font(.largeTitle.weight(.semibold))
      Text(appText("welcome_views.let_idea_continue_da651dd01")).font(.body).foregroundStyle(.secondary).padding(.top, 8)
      HStack(spacing: 16) {
        step(appText("welcome_views.connection_model_c1985760b"), lines: [appText("welcome_views.use_own_api_service_454511d35"), appText("welcome_views.connect_local_models_7762ee001")], number: "01")
        step(appText("welcome_views.prepare_project_0db371ba9"), lines: [appText("welcome_views.link_local_folder_71983067d"), appText("welcome_views.let_put_chat_together_d11772c33")], number: "02")
        step(appText("welcome_views.starting_conversation_b50c0a285"), lines: [appText("welcome_views.keep_chat_item_context_cd646a6bb"), appText("welcome_views.ll_back_any_minute_787458d27")], number: "03")
      }.padding(.top, 40).padding(.bottom, 32)
      Button(appText("welcome_views.configure_first_server_8621a5330")) {
        store.showSettings("服务商", using: openSettings)
      }
      .buttonStyle(.borderedProminent).controlSize(.large).accessibilityIdentifier(
        "onboarding.provider")
      Button(appText("welcome_views.browse_items_first_6848fe219"), action: store.browseProjects).buttonStyle(.plain).padding(.top, 22)
        .accessibilityIdentifier("onboarding.projects")
      Spacer(minLength: 40)
      Text(appText("welcome_views.model_requests_sent_6c682dfd6"))
        .font(.body).foregroundStyle(.secondary).padding(.bottom, 36)
    }.chatContentColumn().frame(maxHeight: .infinity)
  }
  private func step(_ title: String, lines: [String], number: String) -> some View {
    VStack(alignment: .leading, spacing: 10) {
      Text(title).font(.headline)
      VStack(alignment: .leading, spacing: 8) {
        ForEach(lines, id: \.self) { Text($0).font(.body).foregroundStyle(.secondary) }
      }
      Spacer(minLength: 14)
      Text(number).font(.callout.weight(.medium)).foregroundStyle(store.themeTint)
        .padding(.horizontal, 12).padding(.vertical, 5)
        .background(store.themeTint.opacity(0.07), in: Capsule())
    }.padding(18).frame(maxWidth: .infinity, minHeight: 124, maxHeight: 156, alignment: .topLeading)
      .background(Color.primary.opacity(0.025), in: RoundedRectangle(cornerRadius: 14))
      .overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(Color.primary.opacity(0.07)))
  }
}
struct NewConversationView: View {
  @EnvironmentObject var store: WorkspaceStore
  var body: some View {
    GeometryReader { viewport in
      let spacing: CGFloat = viewport.size.height < 330 ? 16 : 24
      let verticalInset: CGFloat = viewport.size.height < 330 ? 8 : 24
      ScrollView {
        VStack(spacing: 8) {
          // Command 可以在第一轮发送前写入队列。空聊天也要显示同一份队列，
          // 只刷新回执，是否投递仍由用户选择并交由现有的恢复检查处理。
          if let chat = store.selected {
            QueuedMessagesView().id(chat)
          }
          if (store.selectedFollowupQueue?.count ?? 0) == 0 {
            Text(appText("welcome_views.what_would_like_8b5467f43")).font(.largeTitle.weight(.semibold))
            Text(appText("welcome_views.start_problem_open_7fa9d4532")).font(.body).foregroundStyle(.secondary)
            HStack(spacing: 12) {
              suggestion(appText("welcome_views.tell_me_what_think_6c32509be"), detail: appText("welcome_views.going_get_clear_idea_98e0339c6"), draft: appText("welcome_views.help_me_get_straight_c3257f4b2"))
              suggestion(appText("welcome_views.understanding_paragraph_a065e4781"), detail: appText("welcome_views.add_text_png_picture_9a2a86c3b"), draft: appText("welcome_views.help_me_understand_following_extracting_0fb741ed8"))
            }.frame(maxWidth: 560).padding(.top, spacing)
          }
        }
        .padding(.vertical, verticalInset)
        .chatContentColumn()
        .frame(minHeight: viewport.size.height)
      }
      .scrollIndicators(.hidden)
    }
  }
  private func suggestion(_ title: String, detail: String, draft: String) -> some View {
    Button {
      store.editDraft(draft)
    } label: {
      VStack(alignment: .leading, spacing: 6) {
        Text(title).font(.headline)
        Text(detail).font(.callout).foregroundStyle(.secondary)
      }.padding(16).frame(maxWidth: .infinity, minHeight: 84, alignment: .leading)
        .background(Color.primary.opacity(0.025), in: RoundedRectangle(cornerRadius: 14))
        .overlay(RoundedRectangle(cornerRadius: 14).strokeBorder(Color.primary.opacity(0.07)))
    }.buttonStyle(.plain).disabled(
      store.selected == nil || store.selected.flatMap({ store.drafts[$0] }) == nil || !store.draft.isEmpty || store.creatingChat)
  }
}
