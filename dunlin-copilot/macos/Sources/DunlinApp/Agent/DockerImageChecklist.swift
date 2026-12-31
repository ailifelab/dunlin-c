import SwiftUI

/// Only signed broker output supplies names. The model supplies one exact ID.
struct LocalDockerImage: Identifiable, Hashable {
  let id: String
  let name: String
  let size: String
  var command: String { "/usr/local/bin/docker image rm --no-prune " + id }
  var summary: String { name + "  ·  " + size }
  static func valid(_ id: String) -> Bool {
    id.utf8.count == 71 && id.hasPrefix("sha256:") &&
      id.utf8.dropFirst(7).allSatisfy { (48...57).contains($0) || (97...102).contains($0) }
  }
  static func requested(_ tool: String, _ arguments: String) -> String? {
    guard tool == "host_exec",
      let fields = try? JSONSerialization.jsonObject(with: Data(arguments.utf8)) as? [String:Any],
      fields.count == 2, fields["program"] as? String == "/usr/local/bin/docker",
      let args = fields["argv"] as? [String], let id = args.last, valid(id),
      [["rmi"], ["image","rm"], ["image","remove"]].contains(Array(args.dropLast())) else { return nil }
    return id
  }
  static func inventory(_ listing: String) -> [Self] {
    struct Record: Decodable { let ID, Repository, Tag, Size: String }
    var result = [Self]()
    var seen = Set<String>(), shared = Set<String>()
    for line in listing.split(separator: "\n") {
      guard let row = try? JSONDecoder().decode(Record.self, from: Data(line.utf8)), valid(row.ID),
            [row.Repository, row.Tag, row.Size].allSatisfy({ !$0.isEmpty && $0.utf8.allSatisfy { (32...126).contains($0) } })
      else { return [] }
      if !seen.insert(row.ID).inserted { shared.insert(row.ID); continue }
      result.append(Self(id: row.ID, name: row.Repository == "<none>" ? appText("docker_image_checklist.label_mirror_74981c700") : row.Repository + ":" + row.Tag, size: row.Size))
    }
    return result.filter { !shared.contains($0.id) }
  }
}

/// Owned by a single ChatRun. No prefix, program-wide or persistent grants.
struct ImageChecklistGrant {
  private var remaining: Set<LocalDockerImage> = []
  private var source: ToolApprovalAudit?
  mutating func replace(_ images: [LocalDockerImage], audit: ToolApprovalAudit) {
    remaining = Set(images)
    source = audit
  }
  mutating func take(_ image: LocalDockerImage) -> ToolApprovalAudit? {
    guard remaining.remove(image) != nil, let source else { return nil }
    return ToolApprovalAudit(via: "turn_class", firstApprovedAt: source.firstApprovedAt, approvedBy: source.approvedBy)
  }
}

@MainActor final class DockerImageQuestion: Identifiable {
  enum Answer { case cancel, revise(String), review([LocalDockerImage]) }
  let id = UUID()
  let images: [LocalDockerImage]
  private var completion: ((Answer) -> Void)?
  init(_ images: [LocalDockerImage], completion: @escaping (Answer) -> Void) {
    self.images = images
    self.completion = completion
  }
  func answer(_ value: Answer) {
    let callback = completion
    completion = nil
    callback?(value)
  }
}

struct DockerImageChecklist: View {
  let question: DockerImageQuestion
  @State private var selected: Set<String>
  @State private var note = ""
  @State private var search = ""
  init(question: DockerImageQuestion) {
    self.question = question
    _selected = State(initialValue: Set(question.images.prefix(1).map(\.id)))
  }
  @MainActor static func preview(_ items: [LocalDockerImage]) -> NSScrollView {
    let view = NSTextView.scrollableTextView()
    view.frame = NSRect(x: 0, y: 0, width: 550, height: 270)
    view.hasHorizontalScroller = false
    view.hasVerticalScroller = true
    guard let text = view.documentView as? NSTextView else { preconditionFailure("Missing image review view") }
    text.isEditable = false
    text.isSelectable = true
    text.isHorizontallyResizable = false
    text.isVerticallyResizable = true
    text.minSize = .zero
    text.maxSize = NSSize(width: CGFloat.greatestFiniteMagnitude, height: CGFloat.greatestFiniteMagnitude)
    text.autoresizingMask = [.width]
    text.textContainer?.widthTracksTextView = true
    text.textContainerInset = NSSize(width: 8, height: 8)
    text.font = .monospacedSystemFont(ofSize: 13, weight: .regular)
    text.string = items.enumerated().map {
      "\($0.offset + 1). \($0.element.summary)\n\($0.element.command)"
    }.joined(separator: "\n\n")
    text.setAccessibilityIdentifier("approval.arguments.text")
    text.scrollRangeToVisible(NSRange(location: 0, length: 0))
    return view
  }

  var body: some View {
    let reply = note.trimmingCharacters(in: .whitespacesAndNewlines)
    VStack(alignment: .leading, spacing: 8) {
      Text(appText("docker_image_checklist.which_local_docker_mirrors_sho_d3f2f3367")).font(.headline)
      Text(appText("docker_image_checklist.only_request_preselected_8bef7ad4e"))
        .font(.callout).foregroundStyle(.secondary)
      if question.images.count > 5 { TextField(appText("docker_image_checklist.search_name_id_5b46bc7ba"), text: $search) }
      ScrollView {
        LazyVStack(alignment: .leading, spacing: 8) {
          ForEach(question.images.filter { search.isEmpty || $0.name.localizedCaseInsensitiveContains(search) || $0.id.contains(search) }) { image in
            Toggle(isOn: Binding(get: { selected.contains(image.id) }, set: { on in
              if on { selected.insert(image.id) } else { selected.remove(image.id) }
            })) {
              VStack(alignment: .leading, spacing: 2) {
                Text(verbatim: image.summary).lineLimit(nil)
                Text(verbatim: image.id).font(.system(.caption, design: .monospaced)).foregroundStyle(.secondary)
                  .fixedSize(horizontal: false, vertical: true).textSelection(.enabled)
              }
            }.toggleStyle(.checkbox).accessibilityIdentifier("image.choice." + image.id)
          }
        }
      }.frame(height: min(148, CGFloat(question.images.count) * 60))
      TextField(appText("docker_image_checklist.other_requirements_send_ai_4790a6825"), text: $note, axis: .vertical)
        .lineLimit(1...3).accessibilityIdentifier("image.revise")
      HStack {
        Button(appText("common.cancel")) { question.answer(.cancel) }
        Spacer()
        if reply.isEmpty {
          Button(appText("docker_image_checklist.checklist_43fac1958", "\(selected.count)")) {
            question.answer(.review(question.images.filter { selected.contains($0.id) }))
          }.disabled(selected.isEmpty || selected.count > 256).accessibilityIdentifier("image.review")
          if selected.count > 256 { Text(appText("docker_image_checklist.maximum_items_per_batch_2828ef7f2")) }
        } else {
          Button(appText("docker_image_checklist.send_changes_949b3c1e3")) { question.answer(.revise(reply)) }
            .disabled(reply.utf8.count > 65536).accessibilityIdentifier("image.reply")
        }
      }
    }.padding(12).background(.regularMaterial, in: RoundedRectangle(cornerRadius: 12))
      .overlay(RoundedRectangle(cornerRadius: 12).stroke(.separator))
  }
}
