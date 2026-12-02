struct KnowledgeBody: Decodable {
  let text, subject, kind, status: String?
  let speaker, speakerType, sourceRole, sourceQuote, quote: String?
  let expiresAt: Int64?
  let sha256, document: String?
  let start, end: Int?
}

struct KnowledgeNode: Decodable, Identifiable {
  let id: String
  let sequence: Int64
  let owner, kind, scope, scopeID, name: String
  let body: KnowledgeBody
  let revision: Int64
  let state, sourceChat: String
  let sourceSequence: Int
  let sourceHash: String
  let independent: Bool
  let created, updated: Int64
  let relatedTo: String?
}

struct KnowledgeSourceLocation: Decodable, Equatable {
  let document: String
  let documentRevision: Int64
  let startByte, endByte: Int
  let text, sourceHash: String
}

extension KnowledgeNode {
  func verifiedDocument(_ current: KnowledgeNode?) -> KnowledgeNode? {
    guard kind == "document", let current, current.id == id,
          current.sequence == sequence, current.revision == revision,
          matchesDocumentScope(current), current.sourceHash == sourceHash else { return nil }
    return current
  }

  func verifiedDocument(_ current: KnowledgeNode?, from source: KnowledgeSourceLocation,
                        revalidated: KnowledgeSourceLocation?) -> KnowledgeNode? {
    guard kind == "chunk", revalidated == source, let current,
          current.id == source.document, current.revision == source.documentRevision,
          matchesDocumentScope(current), current.sourceHash == source.sourceHash else { return nil }
    return current
  }

  private func matchesDocumentScope(_ current: KnowledgeNode) -> Bool {
    current.kind == "document" && current.state == "active" && current.owner == owner &&
      current.scope == scope && current.scopeID == scopeID && current.body.text != nil
  }
}
