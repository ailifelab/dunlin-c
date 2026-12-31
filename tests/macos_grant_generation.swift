import Foundation
import SQLite3
import CDesktop

// Test-only host. No Keychain, model, reset bundle or bearer token.
struct WorkspaceReply<T: Decodable>: Decodable {
  let ok: Bool
  let error: String?
  let data: T?
}
struct PlatformGrantPage: Decodable { let items: [PlatformGrant] }
func readCredential(_ key: String, allowInteraction: Bool) -> Result<String, NSError> {
  if key == "missing" { return .failure(NSError(domain: "fixture", code: 1)) }
  return .success(#"{"endpoint":"https://fixture.invalid/revoke","token":""}"#)
}
func saveCredential(_ key: String, _ value: String, allowInteraction: Bool = true) -> Bool { fatalError("unexpected deletion") }

final class WorkspaceStore {
  struct Handle { let raw: OpaquePointer }
  let handle: Handle?
  let identityEpoch: Int64 = 1
  let queue = DispatchQueue(label: "fixture")
  init(_ db: OpaquePointer) { handle = Handle(raw: db) }
  func accountKey(_ id: String) -> String { id }
  func decode<T: Decodable>(_ raw: UnsafeMutablePointer<CChar>?, as: T.Type) -> T? {
    guard let raw else { return nil }
    defer { dc_free(raw) }
    return try! JSONDecoder().decode(T.self, from: Data(String(cString: raw).utf8))
  }
  func workspaceRequest<T: Decodable>(_ query: [String: Any], as: T.Type,
                                     completion: (WorkspaceReply<T>) -> Void) {
    let request = try! JSONSerialization.data(withJSONObject: query)
    let raw = dc_workspace_request(handle!.raw, String(decoding: request, as: UTF8.self))
    completion(decode(raw, as: WorkspaceReply<T>.self)!)
  }
  func revoke(_ row: PlatformGrant) async -> Bool {
    await withCheckedContinuation { result in
      revokePlatformGrant(row) { result.resume(returning: $0.ok) }
    }
  }
}

@main struct Probe {
  static func main() async throws {
    let root = URL(fileURLWithPath: CommandLine.arguments[1])
    try FileManager.default.createDirectory(at: root, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
    let catalog = dc_identity_open(root.path)!
    dc_identity_close(catalog)
    let db = dc_open(root.path)!
    defer { dc_close(db) }
    precondition(dc_bind_identity(db, "local") != 0 && dc_add_chat(db, "chat", "Owned", "") != 0)
    let store = WorkspaceStore(db)
    var conn: OpaquePointer?
    precondition(sqlite3_open(root.appendingPathComponent("conversations.sqlite").path, &conn) == SQLITE_OK)
    defer { sqlite3_close(conn) }
    let sql = """
      INSERT INTO capability_leases(id,principal,chat,protocol,resource,scope,started,expires,state,generation)
      VALUES ('missing','local','chat','oauth-revocation','missing','fixture',1,2,'active',1),
             ('speech','local','chat','macos-tcc','speech','fixture',1,2,'needs_user',1),
             ('remote','local','chat','oauth-revocation','remote','fixture',1,2,'needs_user',1);
      INSERT INTO remote_grant_endpoints(id,endpoint) VALUES('remote','https://fixture.invalid/revoke'),('missing','https://fixture.invalid/revoke');
      """
    precondition(sqlite3_exec(conn, sql, nil, nil, nil) == SQLITE_OK)
    var failures = 0
    for id in ["speech", "remote", "missing"] {
      func row(_ generation: Int64?, _ state: String = "needs_user") -> PlatformGrant {
        PlatformGrant(id: id, chat: "chat", protocolName: id == "speech" ? "macos-tcc" : "oauth-revocation",
                      scope: "fixture", state: state, started: 1, expires: 2, revoked: 0,
                      generation: generation, sequence: nil)
      }
      let first = await store.revoke(row(1, id == "missing" ? "active" : "needs_user"))
      let stale = await store.revoke(row(1))
      let retry = await store.revoke(row(2))
      let pending = await store.revoke(row(3, "unknown"))
      let absent = await store.revoke(row(nil))
      var query: OpaquePointer?
      let count = "SELECT count(*) FROM capability_revoke_attempts WHERE lease='\(id)'"
      precondition(sqlite3_prepare_v2(conn, count, -1, &query, nil) == SQLITE_OK)
      precondition(sqlite3_step(query) == SQLITE_ROW)
      let attempts = sqlite3_column_int(query, 0)
      sqlite3_finalize(query)
      let settled = "SELECT 1 FROM capability_leases WHERE id='\(id)' AND state='needs_user' AND generation=3"
      precondition(sqlite3_prepare_v2(conn, settled, -1, &query, nil) == SQLITE_OK)
      if sqlite3_step(query) != SQLITE_ROW { failures += 1 }
      sqlite3_finalize(query)
      print(id, first, stale, retry, pending, absent, "attempts", attempts)
      if !first || stale || !retry || pending || absent || attempts != 2 { failures += 1 }
    }
    guard failures == 0 else { exit(1) }
    print("PASS stale, unknown and unversioned actions rejected, fresh manual retry once")
  }
}
