import AppKit
import SwiftUI

struct PublicReasoningView: View {
  @Environment(\.chatBodySize) private var bodySize
  @EnvironmentObject private var store: WorkspaceStore
  let text: String
  let kind: String
  var unavailable = false
  var sourceChat: String? = nil
  var sequence: Int? = nil
  @State private var original = false
  @State private var expanded = false
  var body: some View {
    DisclosureGroup(isExpanded: $expanded) {
      if expanded { expandedBody }
    } label: {
      HStack {
        Text(kind == "summary" ? appText("chat_content.summary_public_reasoning_31f3ccd73") : appText("chat_content.open_reasoning_dc336ab19"))
          .font(.body).foregroundStyle(.secondary)
        if expanded, !unavailable, sourceChat != nil, sequence != nil, reasoningClient != nil {
          Spacer()
          Menu {
            Button(original ? appText("chat_content.return_extension_view_68376537e") : appText("chat_content.view_original_0e0d94a0e")) { original.toggle() }
              .accessibilityIdentifier("reasoning.original")
          } label: {
            Image(systemName: "ellipsis.circle")
          }
          .fixedSize().menuStyle(.borderlessButton).menuIndicator(.hidden)
          .accessibilityLabel(appText("chat_content.arguments_show_options_123fbac63"))
        }
      }
    }
    .tint(Color.secondary)
    .accessibilityIdentifier("chat.public-reasoning")
  }

  private var reasoningClient: PluginClient? {
    store.pluginClients.first { $0.slots?.contains("conversation.chat.reasoning.body") == true }
  }

  @ViewBuilder private var expandedBody: some View {
    if unavailable {
      Text(appText("chat_content.public_reasoning_edb81588c")).font(.callout).foregroundStyle(.secondary)
    } else if !original, let chat = sourceChat, let sequence,
      let client = reasoningClient {
      PluginReasoningBody(client: client, chat: chat, sequence: sequence, text: text)
        .id("\(store.identityEpoch):\(chat):\(sequence):\(client.ownerID)")
    } else {
      Text(text).font(.system(size: max(12, bodySize - 1))).lineSpacing(2).textSelection(.enabled)
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(.top, 10)
    }
  }
}
struct PluginReasoningBody: View {
  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.colorScheme) private var scheme
  let client: PluginClient
  let chat: String
  let sequence: Int
  let text: String
  @State private var height: CGFloat = 48
  var body: some View {
    PluginClientSurface(client: client, chat: chat, onFault: { diagnostic in
      store.extensionRequest(client.owner.merging(["op":"extensions.clientFault","diagnostic":diagnostic]) { _, new in new },
                             as: [ExtensionRow].self) { _ in store.refreshPluginPages(); store.pollExtensionHealth() }
    }, slot: "conversation.chat.reasoning.body", reasoningText: text,
      theme: scheme == .dark ? "dark" : "light", themeDefinition: store.pluginThemeDefinition,
      onContentHeight: { height = $0 },
      onRequest: { command, args, reply in
        guard store.selected == chat, store.showReasoning,
              store.messages.contains(where: { $0.sequence == sequence && $0.reasoning == text }),
              store.pluginClients.contains(where: { $0.ownerID == client.ownerID }) else {
          reply(nil,appText("chat_content.chat_plugin_changed_262d17b48")); return
        }
        if command == "reasoning.service" {
          guard let method = args["method"] as? String, ["limits","translate"].contains(method) else {
            reply(nil,appText("chat_content.unknown_translation_service_me_5d8ae137f")); return
          }
          var parameters: [[String:Any]] = []
          if method == "translate" {
            guard let request = args["request"] as? [String:Any], let source = request["text"] as? String,
              !source.isEmpty, text.contains(source), request["sessionId"] as? String == chat else {
              reply(nil,appText("chat_content.translation_source_changed_204aed813")); return
            }
            parameters = [request]
          }
          store.pluginClientRequest(client, chat: chat, command: "rpc",
            args: ["namespace":"cotTranslation","method":method,"args":parameters], reply: reply)
        } else if ["storage.read","storage.write","theme.presentation","config.set"].contains(command) {
          store.pluginClientRequest(client, chat: chat, command: command, args: args, reply: reply)
        } else {
          reply(nil,appText("chat_content.open_reasoning_extension_does_3c8b17158"))
        }
      })
      .frame(height: height)
      .accessibilityIdentifier("reasoning.extension")
  }
}
struct ChatAssistantHeader: View {
  var showAvatar = true
  var modelName: String? = nil
  var body: some View {
    HStack(spacing: 8) {
      if showAvatar {
        Text("D").font(.title3.weight(.semibold)).foregroundStyle(
          Color(nsColor: .textBackgroundColor)
        )
        .frame(width: 29, height: 29).background(
          Color.primary, in: RoundedRectangle(cornerRadius: 8)
        )
        .accessibilityHidden(true)
      }
      Text("Dunlin Copilot").font(.headline)
      if let modelName, !modelName.isEmpty {
        Spacer()
        Text(modelName).font(.callout).foregroundStyle(.secondary).lineLimit(1)
          .truncationMode(.middle)
      }
    }
  }
}
struct ChatCopyButton: View {
  let text: String
  let label: String
  @State private var copied = false
  var body: some View {
    Button {
      let board = NSPasteboard.general
      board.clearContents()
      copied = board.setString(text, forType: .string)
    } label: {
      Label(copied ? appText("chat_content.copyed_8f6f8d979") : label, systemImage: copied ? "checkmark" : "doc.on.doc")
    }
    .buttonStyle(.plain).font(.callout).foregroundStyle(.secondary)
    .disabled(text.isEmpty).help(label).accessibilityLabel(copied ? appText("chat_content.copyed_8f6f8d979") : label)
    .task(id: copied) {
      guard copied else { return }
      try? await Task.sleep(for: .seconds(1.6))
      if !Task.isCancelled { copied = false }
    }
  }
}

struct ChatLongSource: View {
  @Environment(\.chatBodySize) private var bodySize
  @State private var reading = false
  let source: String

  static func needsPreview(_ source: String) -> Bool {
    source.utf8.count > 128 * 1024
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 8) {
      Text(String(source.unicodeScalars.prefix(1200)))
        .font(.system(size: bodySize)).lineLimit(12).textSelection(.enabled)
      HStack {
        Button(appText("chat_content.view_full_message_6264d9e84")) { reading = true }
          .accessibilityIdentifier("chat.long-source.open")
        ChatCopyButton(text: source, label: appText("chat_content.copy_original_2e8a27d3a"))
      }
    }
    .sheet(isPresented: $reading) {
      ChatLongSourceReader(source: source)
    }
  }
}

private struct ChatLongSourceReader: View {
  @Environment(\.dismiss) private var dismiss
  @Environment(\.chatBodySize) private var bodySize
  @State private var page = 0
  let source: String
  private let pageSize = 8192

  var body: some View {
    let scalars = source.unicodeScalars
    let last = (scalars.count - 1) / pageSize
    let text = String(scalars.dropFirst(page * pageSize).prefix(pageSize))
    VStack(alignment: .leading, spacing: 14) {
      Text(appText("chat_content.open_message_1c5523a6d")).font(.headline)
      ScrollView {
        Text(text).font(.system(size: bodySize)).textSelection(.enabled)
          .frame(maxWidth: .infinity, alignment: .leading)
          .accessibilityIdentifier("chat.long-source.text")
      }.id(page)
      HStack {
        Button(appText("common.previous")) { page -= 1 }.disabled(page == 0)
          .accessibilityIdentifier("chat.long-source.previous")
        Text("\(page + 1) / \(last + 1)").monospacedDigit()
          .accessibilityIdentifier("chat.long-source.position")
        Button(appText("common.next")) { page += 1 }.disabled(page == last)
          .accessibilityIdentifier("chat.long-source.next")
        Button(appText("chat_content.end_page_4aa79629b")) { page = last }.disabled(page == last)
          .accessibilityIdentifier("chat.long-source.last")
        Spacer()
        ChatCopyButton(text: source, label: appText("chat_content.copy_original_2e8a27d3a"))
        SheetDismissButton(appText("common.done"), dismiss: dismiss).keyboardShortcut(.cancelAction)
          .accessibilityIdentifier("chat.long-source.close")
      }
    }.padding(20).frame(width: 650, height: 450)
      .accessibilityElement(children: .contain)
      .accessibilityIdentifier("chat.long-source.reader")
  }
}
