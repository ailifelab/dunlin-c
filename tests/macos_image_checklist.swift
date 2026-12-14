import SwiftUI

@main struct ChecklistTests {
  @MainActor static func main() {
    NSApplication.shared.setActivationPolicy(.prohibited)
    let a = "sha256:" + String(repeating: "a", count: 64)
    let b = "sha256:" + String(repeating: "b", count: 64)
    let c = "sha256:" + String(repeating: "c", count: 64)
    func request(_ args: [String], path: String = "/usr/local/bin/docker") -> String? {
      let data = try! JSONSerialization.data(withJSONObject: ["argv": args, "program": path])
      return LocalDockerImage.requested("host_exec", String(decoding: data, as: UTF8.self))
    }
    precondition(request(["image","rm",a]) == a && request(["rmi",b]) == b)
    precondition(request(["image","remove",c]) == c)
    precondition(request(["image","rm",a,b]) == nil && request(["rmi","-f",a]) == nil)
    precondition(request(["rmi",a], path: "/tmp/docker") == nil && request(["rm",a]) == nil)
    precondition(request(["rmi",String(a.prefix(24))]) == nil && request(["-H","remote","rmi",b]) == nil)
    func row(_ id: String, _ name: String) -> String {
      "{\"ID\":\"\(id)\",\"Repository\":\"\(name)\",\"Tag\":\"latest\",\"Size\":\"434MB\"}"
    }
    let listing = [row(a,"alpha"),row(b,"beta"),row(c,"gamma"),row(c,"other")].joined(separator:"\n")
    let images = LocalDockerImage.inventory(listing)
    precondition(images.count == 2 && images[0].summary.contains("alpha:latest"))
    precondition(images[0].command == "/usr/local/bin/docker image rm --no-prune " + a)
    precondition(LocalDockerImage.inventory(listing+"\n{").isEmpty)
    let preview = DockerImageChecklist.preview(Array(repeating: images, count: 40).flatMap { $0 })
    preview.layoutSubtreeIfNeeded()
    let text = preview.documentView as! NSTextView
    text.layoutManager?.ensureLayout(for: text.textContainer!)
    precondition(text.string.hasPrefix("1. alpha:latest") && text.string.contains("80. beta:latest"))
    precondition(!text.isEditable && text.isSelectable && text.string.hasSuffix(images[1].command))
    precondition(text.frame.height > preview.contentSize.height)
    text.scrollRangeToVisible(NSRange(location: text.string.utf16.count-1, length: 1))
    precondition(preview.contentView.bounds.origin.y > 0)
    var grant = ImageChecklistGrant()
    let source = ToolApprovalAudit(via:"manual",firstApprovedAt:42,approvedBy:"user")
    grant.replace([images[1]], audit: source)
    precondition(grant.take(images[0]) == nil)
    precondition(grant.take(LocalDockerImage(id:b,name:"changed",size:"434MB")) == nil)
    let audit = grant.take(images[1])
    precondition(audit?.via == "turn_class" && audit?.firstApprovedAt == 42 && grant.take(images[1]) == nil)
    var answered = 0
    let question = DockerImageQuestion(images) { value in
      guard case .revise("只保留 beta") = value else { fatalError("unexpected authorization") }
      answered += 1
    }
    let view = NSHostingView(rootView: DockerImageChecklist(question:question))
    view.frame = NSRect(x:0,y:0,width:560,height:360)
    view.layoutSubtreeIfNeeded()
    precondition(view.fittingSize.height > 100)
    question.answer(.revise("只保留 beta"))
    question.answer(.review(images))
    precondition(answered == 1)
    print("PASS native checklist, broker rows, exact ID, changed tags, single use, custom answer")
  }
}
