import AppKit
import ImageIO
import SwiftUI

struct AttachmentCard: View {
  @EnvironmentObject var store: WorkspaceStore
  let attachment: ChatAttachment
  let chat: String
  var pending = false
  @State private var image: NSImage?
  @State private var imageRequest = UUID()
  var body: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack(spacing: 12) {
        Button { store.viewAttachment(attachment, chat: chat) } label: {
          HStack(spacing: 12) {
            Image(systemName: attachment.format == "png" ? "photo" : "doc.text")
              .font(.title2).foregroundStyle(.secondary)
            VStack(alignment: .leading, spacing: 4) {
              Text(attachment.name).font(.body.weight(.medium)).lineLimit(2)
              Text(attachment.detail).font(.caption).foregroundStyle(.secondary)
            }
          }.frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
        }.buttonStyle(.plain).disabled(store.attachmentBusy)
          .help(appText("attachment_views.look_attachment_content_e6fd27db0", "\(attachment.name)"))
          .accessibilityLabel(appText("attachment_views.view_attachments_f5fa732be", "\(attachment.name)", "\(attachment.detail)"))
          .accessibilityIdentifier(pending ? "attachment.pending.preview" : "attachment.history.\(attachment.id)")
        if pending {
          Button { store.removeAttachment(attachment) } label: {
            Image(systemName: "xmark.circle.fill").foregroundStyle(.secondary)
          }.buttonStyle(.plain).help(appText("attachment_views.remove_pending_attachment_9c883601f"))
            .accessibilityLabel(appText("attachment_views.remove_pending_attachments_23cd24e84", "\(attachment.name)"))
            .accessibilityHint(appText("attachment_views.removes_original_document_831b24c02"))
            .disabled(attachment.id == store.pendingAttachment?.id ? !store.canEditAttachment : !store.canOrganizeDraftAttachments)
            .accessibilityIdentifier("attachment.remove")
        }
      }
      if let image, !pending {
        Button { store.viewAttachment(attachment, chat: chat) } label: {
          Image(nsImage: image).resizable().scaledToFit().frame(maxWidth: 300, maxHeight: 220)
            .clipShape(RoundedRectangle(cornerRadius: 8))
        }.buttonStyle(.plain).accessibilityLabel(appText("attachment_views.preview_picture_4a2388999", "\(attachment.name)"))
      }
    }.padding(12).background(Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 10))
      .task(id: "\(store.identityEpoch):\(chat):\(attachment.id):\(pending)") {
        let request = UUID()
        imageRequest = request
        image = nil
        let epoch = store.identityEpoch
        guard attachment.format == "png", !pending else { return }
        store.readAttachment(attachment, chat: chat) { reply in
          guard imageRequest == request, store.identityEpoch == epoch,
            store.selected == chat, let data = reply.data?.png else { return }
          DispatchQueue.global(qos: .utility).async {
            let decoded = decodeAttachmentImage(data)
            DispatchQueue.main.async {
              guard imageRequest == request, store.identityEpoch == epoch, store.selected == chat else { return }
              self.image = decoded
            }
          }
        }
      }
      .onDisappear { imageRequest = UUID(); image = nil }
  }
}
struct AttachmentPreviewView: View {
  @EnvironmentObject var store: WorkspaceStore
  let selection: AttachmentSelection
  @State private var image: NSImage?
  @State private var decoding = true
  @State private var decodeError = false
  @State private var imageRequest = UUID()
  var body: some View {
    VStack(alignment: .leading, spacing: 22) {
      Text(selection.adding ? appText("attachment_views.add_context_e337a057f") : appText("attachment_views.view_original_attachments_d3bab50b7"))
        .font(.title.weight(.semibold))
      Text(selection.adding
        ? (selection.payload.format == "file" ? appText("attachment_views.messages_provide_file_informat_7ab5462bf") : appText("attachment_views.these_sent_4610cd800"))
        : (selection.payload.format == "file" ? appText("attachment_views.export_saved_d9e7f1b8a") : appText("attachment_views.displays_original_stored_conte_2091d6b14")))
        .font(.callout).foregroundStyle(.secondary)
      VStack(alignment: .leading, spacing: 6) {
        Text(selection.payload.name).font(.headline.weight(.medium))
        Text(selection.payload.record.detail).font(.caption).foregroundStyle(.secondary)
        if selection.payload.kind == "screenshot" {
          Text(appText("attachment_views.system_selected_window_screen_d6e7cc5ed"))
            .font(.caption).foregroundStyle(.secondary)
        }
      }.padding(16).frame(maxWidth: .infinity, alignment: .leading)
        .background(Color.primary.opacity(0.035), in: RoundedRectangle(cornerRadius: 10))
      Text(selection.payload.format == "file" ? appText("attachment_views.file_information_800e19b42") : appText("attachment_views.content_preview_fb12af752")).font(.body.weight(.semibold))
      Group {
        if selection.payload.format == "png" {
          if let image {
            ScrollView([.horizontal, .vertical]) {
              Image(nsImage: image).resizable().scaledToFit().frame(maxWidth: 660, maxHeight: 340)
                .padding(14)
            }
          } else if decoding { ProgressView(appText("attachment_views.reading_pictures_0ecc16e7f")).frame(maxWidth: .infinity, maxHeight: .infinity) }
          else { ContentUnavailableView(appText("attachment_views.system_show_a313cda45"), systemImage: "photo.badge.exclamationmark") }
        } else if selection.payload.format == "file" {
          ContentUnavailableView(appText("attachment_views.binary_file_4e8c1baac"), systemImage: "doc",
            description: Text(selection.payload.mime))
        } else {
          ScrollView {
            Text(selection.payload.text?.isEmpty == false ? selection.payload.text! : appText("attachment_views.empty_text_files_e42ef7b36"))
              .font(.system(.body, design: .monospaced)).textSelection(.enabled)
              .frame(maxWidth: .infinity, alignment: .leading).padding(16)
          }
        }
      }.frame(height: 330).frame(maxWidth: .infinity)
        .background(Color(nsColor: .textBackgroundColor), in: RoundedRectangle(cornerRadius: 10))
        .overlay(RoundedRectangle(cornerRadius: 10).stroke(Color.primary.opacity(0.1), lineWidth: 1))
      if selection.adding {
        Text(selection.expectedID == nil
          ? appText("attachment_views.text_0718c3d0b")
          : appText("attachment_views.add_replace_0bfd83ddd"))
          .font(.caption).foregroundStyle(.secondary)
      }
      if !store.attachmentError.isEmpty {
        Text(store.attachmentError).font(.callout).foregroundStyle(.red).textSelection(.enabled)
      }
      HStack {
        if !selection.adding, let png = selection.payload.png, !decodeError {
          Button(appText("attachment_views.copy_pictures_4c2b82e6b")) {
            NSPasteboard.general.clearContents()
            NSPasteboard.general.setData(png, forType: .png)
          }.accessibilityIdentifier("attachment.copyImage")
        }
        if !selection.adding, selection.payload.format == "file" {
          Button(appText("attachment_views.save_original_file_d6b0acbc1")) {
            let panel = NSSavePanel()
            panel.title = appText("attachment_views.save_original_file_84a2079ee")
            panel.nameFieldStringValue = (selection.payload.name as NSString).lastPathComponent
            guard panel.runModal() == .OK, let destination = panel.url else { return }
            store.exportAttachment(selection, to: destination)
          }.disabled(store.attachmentBusy || selection.payload.opaqueFile == nil)
            .accessibilityIdentifier("attachment.saveOriginal")
        }
        Spacer()
        Button(selection.adding ? appText("common.cancel") : appText("common.done")) { store.attachmentSelection = nil }
          .keyboardShortcut(.cancelAction).disabled(store.attachmentBusy)
          .accessibilityIdentifier("attachment.preview.cancel")
        if selection.adding {
          Button(store.attachmentBusy ? appText("attachment_views.adding_cc708a7a2") : appText("attachment_views.add_context_949c38196")) { store.addSelectedAttachment(selection) }
            .buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
            .disabled(store.attachmentBusy || (selection.payload.format == "png" && (decoding || decodeError)))
            .accessibilityIdentifier("attachment.preview.add")
        }
      }
    }.padding(32).frame(width: 760).interactiveDismissDisabled(store.attachmentBusy)
      .accessibilityElement(children: .contain).accessibilityIdentifier("attachment.preview")
      .task(id: selection.id) {
        let request = UUID()
        imageRequest = request
        image = nil; decoding = true; decodeError = false
        guard selection.payload.format == "png", let data = selection.payload.png else {
          decoding = false
          return
        }
        DispatchQueue.global(qos: .utility).async {
          let decoded = decodeAttachmentImage(data)
          DispatchQueue.main.async {
            guard imageRequest == request, store.identityEpoch == selection.epoch,
              store.selected == selection.chat, store.attachmentSelection?.id == selection.id else { return }
            image = decoded; decoding = false; decodeError = decoded == nil
          }
        }
      }
      .onDisappear { imageRequest = UUID() }
  }
}
private func decodeAttachmentImage(_ data: Data) -> NSImage? {
  guard data.count <= 1_048_576, let source = CGImageSourceCreateWithData(data as CFData, nil),
    let cg = CGImageSourceCreateImageAtIndex(source, 0, nil), cg.width <= 1024, cg.height <= 1024
  else { return nil }
  return NSImage(cgImage: cg, size: NSSize(width: cg.width, height: cg.height))
}
