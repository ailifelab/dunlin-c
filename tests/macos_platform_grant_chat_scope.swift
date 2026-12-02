import CDesktop
import Foundation
import SQLite3

@main struct MacPlatformGrantChatScope {
    struct Grant: Decodable, Equatable {
        let id: String
        let chat: String
        let state: String
        let generation: Int
        let revoked: Int
    }

    struct Attempt: Decodable, Equatable {
        let generation: Int
        let state: String
    }

    struct Reply<Value: Decodable>: Decodable {
        let ok: Bool
        let error: String?
        let data: Value?
    }

    static func read<Value: Decodable>(
        at root: URL, _ request: [String: String], as type: Value.Type
    ) throws -> Reply<Value> {
        let json = try JSONEncoder().encode(request)
        guard let raw = dc_read_view(root.path, String(decoding: json, as: UTF8.self)) else {
            fatalError("No reply from the desktop reader")
        }
        defer { dc_free(raw) }
        return try JSONDecoder().decode(Reply<Value>.self, from: Data(String(cString: raw).utf8))
    }

    static func seed(_ root: URL) throws {
        try FileManager.default.createDirectory(
            at: root, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        guard let catalog = dc_identity_open(root.path) else { fatalError("Unable to create fixture identities") }
        dc_identity_close(catalog)
        guard let store = dc_open(root.path) else { fatalError("Unable to open fixture store") }
        let ready = dc_bind_identity(store, "local") != 0
            && dc_add_chat(store, "chat-a", "Fixture A", "") != 0
            && dc_add_chat(store, "chat-b", "Fixture B", "") != 0
        dc_close(store)
        precondition(ready, "Unable to initialize fixture chats")

        var db: OpaquePointer?
        precondition(sqlite3_open(root.appendingPathComponent("conversations.sqlite").path, &db) == SQLITE_OK)
        defer { sqlite3_close(db) }
        let sql = """
            BEGIN;
            INSERT INTO capability_leases
              (id,principal,chat,protocol,resource,scope,started,expires,state,generation)
              VALUES ('old-speech','local','chat-a','macos-tcc','speech','old',100,200,'needs_user',1),
                     ('foreign-speech','another-owner','chat-a','macos-tcc','speech','foreign',999,1000,'expired',0);
            INSERT INTO capability_revoke_attempts VALUES ('old-speech',1,150,'needs_user');
            WITH RECURSIVE fixture(n) AS (VALUES(1) UNION ALL SELECT n+1 FROM fixture WHERE n<200)
              INSERT INTO capability_leases
                (id,principal,chat,protocol,resource,scope,started,expires,state)
                SELECT 'new-'||n||'-speech','local','chat-b','macos-tcc','speech','new',200+n,500,'expired'
                FROM fixture;
            COMMIT;
            """
        let result = sqlite3_exec(db, sql, nil, nil, nil)
        precondition(result == SQLITE_OK, String(cString: sqlite3_errmsg(db)))
    }

    static func main() throws {
        let args = CommandLine.arguments
        let seedOnly = args.count == 3 && args[2] == "--seed-only"
        guard args.count == 2 || seedOnly else { fatalError("Pass a fresh fixture data directory [--seed-only]") }
        let root = URL(fileURLWithPath: args[1], isDirectory: true)
        try seed(root)
        if seedOnly { return }
        let database = root.appendingPathComponent("conversations.sqlite")
        let original = try Data(contentsOf: database)

        let global = try read(at: root, ["op": "grants.platform.list"], as: [Grant].self)
        let newestFirst = (1...200).reversed().map { "new-\($0)-speech" }
        precondition(global.ok && global.data?.map(\.id) == newestFirst)
        let first = try read(at: root, ["op": "grants.platform.list", "chat": "chat-a"], as: [Grant].self)
        let second = try read(at: root, ["op": "grants.platform.list", "chat": "chat-b"], as: [Grant].self)
        let empty = try read(at: root, ["op": "grants.platform.list", "chat": "missing"], as: [Grant].self)
        let receipt = try read(
            at: root, ["op": "grants.platform.attempts", "id": "old-speech"], as: [Attempt].self)
        precondition(receipt.ok && receipt.data == [Attempt(generation: 1, state: "needs_user")])
        let after = try Data(contentsOf: database)
        precondition(after == original, "Opening grant views changed the fixture database")

        let expected = [Grant(id: "old-speech", chat: "chat-a", state: "needs_user", generation: 1, revoked: 0)]
        guard first.ok, first.data == expected, second.ok, second.data == global.data,
              empty.ok, empty.data == [] else {
            print("FAIL A returned \(first.data?.count ?? -1) rows; A result after Swift chat filtering " +
                  "\(first.data?.filter { $0.chat == "chat-a" }.map(\.id) ?? []); " +
                  "B returned \(second.data?.count ?? -1); missing chat returned \(empty.data?.count ?? -1)")
            exit(1)
        }
        print("PASS Swift-to-C read restores the chat A manual revocation row and receipt")
        print("PASS chat B and global retain the newest 200 in order; missing chat and foreign principal excluded")
        print("PASS all reads preserve persisted grants byte-for-byte")

        let invalid = try read(
            at: root, ["op": "grants.platform.list", "chat": String(repeating: "a", count: 129)], as: [Grant].self)
        precondition(!invalid.ok && invalid.error == "invalid_grant_chat" && invalid.data == nil)

        guard let store = dc_open(root.path) else { fatalError("Unable to reopen fixture store") }
        defer { dc_close(store) }
        // Speech always returns needs_user, and this store has no configured OS reset bundle.
        guard let raw = dc_workspace_request(store, #"{"op":"grants.platform.revoke","id":"old-speech"}"#) else {
            fatalError("No manual-action response")
        }
        defer { dc_free(raw) }
        let action = try JSONDecoder().decode(Reply<[Grant]>.self, from: Data(String(cString: raw).utf8))
        precondition(action.ok && action.data == global.data, "Action response must preserve the global list")
        let refreshed = try read(at: root, ["op": "grants.platform.list", "chat": "chat-a"], as: [Grant].self)
        let updated = Grant(id: "old-speech", chat: "chat-a", state: "needs_user", generation: 2, revoked: 0)
        precondition(refreshed.ok && refreshed.data == [updated])
        let attempts = try read(
            at: root, ["op": "grants.platform.attempts", "id": "old-speech"], as: [Attempt].self)
        precondition(attempts.ok && attempts.data == [
            Attempt(generation: 2, state: "needs_user"), Attempt(generation: 1, state: "needs_user"),
        ])
        print("PASS scoped post-revoke read exposes the settled manual-action result and both attempts")

        var db: OpaquePointer?
        precondition(sqlite3_open(database.path, &db) == SQLITE_OK)
        let seedRemote = """
            INSERT INTO capability_leases
              (id,principal,chat,protocol,resource,scope,started,expires,state,generation,revoked)
              VALUES ('old-remote','local','chat-a','oauth-revocation','remote','synthetic',101,200,'revoked',1,150),
                     ('other-remote','local','chat-a','oauth-revocation','remote','synthetic',102,200,'retry',1,NULL);
            """
        let seeded = sqlite3_exec(db, seedRemote, nil, nil, nil)
        sqlite3_close(db)
        precondition(seeded == SQLITE_OK)

        func listForCleanup(chat: String?) throws -> [Grant] {
            var request = ["op": "grants.platform.list"]
            if let chat { request["chat"] = chat }
            let json = try JSONEncoder().encode(request)
            guard let raw = dc_workspace_request(store, String(decoding: json, as: UTF8.self)) else {
                fatalError("No grant listing from the writer")
            }
            defer { dc_free(raw) }
            let reply = try JSONDecoder().decode(Reply<[Grant]>.self, from: Data(String(cString: raw).utf8))
            guard reply.ok, let grants = reply.data else { fatalError("Missing grant listing") }
            return grants
        }
        let globalForCleanup = try listForCleanup(chat: nil)
        precondition(globalForCleanup == global.data)
        let scopedForCleanup = try listForCleanup(chat: "chat-a")
        precondition(scopedForCleanup.first { $0.id == "old-remote" }?.state == "revoked")
        precondition(scopedForCleanup.first { $0.id == "other-remote" }?.state == "retry")
        precondition(scopedForCleanup.first { $0.id == "missing-remote" } == nil)
        print("PASS scoped writer lookup distinguishes a confirmed old remote row from retry and absence")
    }
}
