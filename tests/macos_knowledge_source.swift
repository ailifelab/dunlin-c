import Foundation

private struct Reply<T: Decodable>: Decodable {
  let ok: Bool
  let data: T?
  var value: T? { ok ? data : nil }
}

private struct Fixture: Decodable {
  let listing, moved, originalChunk, projectChunk: KnowledgeNode
  let current, foreign, movedLookup, survivingDocument, removedDocument: Reply<KnowledgeNode>
  let originalSource, rebuiltSource, movedSource, projectSource, removedChunk: Reply<KnowledgeSourceLocation>
}

@main
struct KnowledgeSourceRegression {
  static func main() throws {
    let data = try Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[1]))
    let fixture = try JSONDecoder().decode(Fixture.self, from: data)
    let text = fixture.listing.body.text
    precondition(text?.contains("原始资料") == true)
    precondition(fixture.listing.verifiedDocument(fixture.current.value)?.body.text == text)
    precondition(fixture.listing.verifiedDocument(fixture.foreign.value) == nil)
    precondition(fixture.listing.verifiedDocument(fixture.movedLookup.value) == nil)
    precondition(fixture.listing.verifiedDocument(fixture.removedDocument.value) == nil)
    precondition(fixture.moved.verifiedDocument(fixture.movedLookup.value)?.body.text == text)
    print("PASS native document gate shows live body and rejects cross-identity, moved and deleted cached references")

    let original = try require(fixture.originalSource.value)
    let project = try require(fixture.projectSource.value)
    precondition(original.startByte == 0 && original.endByte == text?.utf8.count)
    precondition(original.text == text)
    precondition(fixture.originalChunk.verifiedDocument(fixture.current.value, from: original,
                                                        revalidated: fixture.rebuiltSource.value)?.body.text == text)
    precondition(fixture.originalChunk.verifiedDocument(fixture.movedLookup.value, from: original,
                                                        revalidated: fixture.movedSource.value) == nil)
    precondition(fixture.projectChunk.verifiedDocument(fixture.movedLookup.value, from: project,
                                                       revalidated: project)?.body.text == text)
    precondition(fixture.projectChunk.verifiedDocument(fixture.survivingDocument.value, from: project,
                                                       revalidated: fixture.removedChunk.value) == nil)
    precondition(fixture.projectChunk.verifiedDocument(fixture.removedDocument.value, from: project,
                                                       revalidated: project) == nil)
    print("PASS native full-document gate preserves exact UTF-8 source through reindex and rejects revoked chunks even when their document survives")
  }

  private static func require<T>(_ value: T?) throws -> T {
    guard let value else { throw CocoaError(.fileReadCorruptFile) }
    return value
  }
}
