import AppKit
import SwiftUI
import UniformTypeIdentifiers

struct SharedSkillPackage: Codable, Identifiable {
  struct Content: Codable {
    let title: String
    let applicability: String
    let steps: [String]
    let checks: [String]

    var request: [String: Any] {
      ["title": title, "applicability": applicability, "steps": steps, "checks": checks]
    }
  }

  let format: String
  let content: Content
  let digest: String
  var id: String { digest }
  var request: [String: Any] { ["format": format, "content": content.request, "digest": digest] }

  static func read(_ url: URL) throws -> [String: Any] {
    let fd = open(url.path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)
    guard fd >= 0 else { throw CocoaError(.fileReadNoPermission) }
    let handle = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
    var info = stat()
    let limit = 65_536
    guard fstat(fd, &info) == 0, info.st_mode & S_IFMT == S_IFREG, info.st_size <= limit,
          let data = try handle.read(upToCount: limit + 1), data.count <= limit,
          let object = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
      throw CocoaError(.fileReadCorruptFile)
    }
    return object
  }
}

struct SharedSkillPreview: View {
  let package: SharedSkillPackage

  var body: some View {
    ScrollView {
      VStack(alignment: .leading, spacing: 9) {
        Text(package.content.title).font(.headline)
        Text(package.content.applicability)
        Text(appText("skill_sharing.implementation_steps_97017fc05")).font(.subheadline.bold())
        Text(package.content.steps.joined(separator: "\n"))
        Text(appText("skill_sharing.authentication_method_52373e434")).font(.subheadline.bold())
        Text(package.content.checks.joined(separator: "\n"))
        Text(appText("skill_sharing.executive_summary_03d1af703", "\(package.digest)")).font(.caption.monospaced()).foregroundStyle(.secondary)
      }.textSelection(.enabled).frame(maxWidth: .infinity, alignment: .leading)
    }
  }
}

struct SkillShareEditor: View {
  private struct Review: Decodable {
    let package: SharedSkillPackage
    let reviewDigest: String
  }

  @EnvironmentObject private var store: WorkspaceStore
  @Environment(\.dismiss) private var dismiss
  let draft: PrivateSkillDraft
  @State private var title = ""
  @State private var applicability = ""
  @State private var steps = ""
  @State private var checks = ""
  @State private var review: Review?
  @State private var busy = false
  @State private var status = ""

  var body: some View {
    VStack(alignment: .leading, spacing: 14) {
      Text(appText("skill_sharing.share_skill_copy_3db97c925")).font(.title2)
      if let review {
        SharedSkillPreview(package: review.package)
      } else {
        Text(appText("skill_sharing.fill_information_4bab5af25"))
          .foregroundStyle(.secondary)
        Form {
          TextField(appText("skill_sharing.public_name_2dabfa0f7"), text: $title).accessibilityIdentifier("skills.share.title")
          TextField(appText("skill_sharing.conditions_public_application_6379a66a1"), text: $applicability).accessibilityIdentifier("skills.share.applicability")
          TextField(appText("skill_sharing.public_implementation_steps_on_d678c0ce0"), text: $steps, axis: .vertical).lineLimit(3...5)
            .accessibilityIdentifier("skills.share.steps")
          TextField(appText("skill_sharing.public_means_validation_one_1ee813dcb"), text: $checks, axis: .vertical).lineLimit(3...5)
            .accessibilityIdentifier("skills.share.checks")
        }
      }
      if !status.isEmpty { Text(status).foregroundStyle(.secondary) }
      HStack {
        SheetDismissButton(appText("common.cancel"), dismiss: dismiss)
        Spacer()
        if let review {
          Button(appText("skill_sharing.returns_changes_3160fc915")) { self.review = nil; status = "" }
          Button(appText("skill_sharing.confirm_save_files_0641443f3")) { export(review) }.buttonStyle(.borderedProminent)
        } else {
          Button(appText("skill_sharing.preview_share_content_3c6f86b12")) { preview() }.buttonStyle(.borderedProminent)
        }
      }
    }.disabled(busy).padding(24).frame(width: 600, height: 440)
      .onChange(of: store.identityEpoch) { _, _ in dismiss() }
  }

  private func lines(_ value: String) -> [String] {
    value.split(whereSeparator: \.isNewline)
      .map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
  }

  private func preview() {
    let fields = SharedSkillPackage.Content(title: title, applicability: applicability,
                                            steps: lines(steps), checks: lines(checks))
    busy = true
    status = ""
    store.workspaceRequest(["op": "skills.drafts.sharePreview", "id": draft.id,
                            "revision": draft.revision, "content": fields.request], as: Review.self) { result in
      busy = false
      review = result.data
      if review == nil { status = result.error == "invalid_shared_skill"
        ? appText("skill_sharing.check_name_conditions_dcc89beac") : appText("skill_sharing.draft_source_58128cb4e") }
    }
  }

  private func export(_ review: Review) {
    let epoch = store.identityEpoch
    let panel = NSSavePanel()
    panel.allowedContentTypes = [.json]
    panel.nameFieldStringValue = "dunlin-shared-skill.json"
    busy = true
    panel.begin { response in
      guard response == .OK, let url = panel.url, store.identityEpoch == epoch else { busy = false; return }
      save(review, to: url)
    }
  }

  private func save(_ review: Review, to url: URL) {
    store.workspaceRequest(["op": "skills.drafts.shareExport", "id": draft.id,
                            "revision": draft.revision, "content": review.package.content.request,
                            "reviewDigest": review.reviewDigest], as: SharedSkillPackage.self) { result in
      busy = false
      guard let package = result.data else { status = appText("skill_sharing.source_changed_779d2c115"); return }
      do {
        try JSONEncoder().encode(package).write(to: url, options: .atomic)
        dismiss()
      } catch {
        status = appText("skill_sharing.couldnt_save_shared_file_check_f589af45e")
      }
    }
  }
}
