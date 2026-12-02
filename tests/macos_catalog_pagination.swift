import AppKit
import Foundation

@main struct NativeCatalogPaginationCheck {
    @MainActor static func main() async {
        let app = NSApplication.shared
        app.setActivationPolicy(.accessory)
        app.finishLaunching()
        let store = WorkspaceStore()
        for _ in 0..<240 {
            if store.configurationReady && !store.creatingChat { break }
            try? await Task.sleep(for: .milliseconds(60))
        }
        precondition(store.configurationReady)
        if CommandLine.arguments.contains("--catalog-skill-admission") {
            await pendingSkillDependency(store)
            return
        }
        if CommandLine.arguments.contains("--catalog-install-plan") {
            await installReviewedPlan(store)
            return
        }
        if CommandLine.arguments.contains("--catalog-mixed-packages") {
            await installReviewedPlan(store, mixed: true)
            return
        }
        if CommandLine.arguments.contains("--catalog-dependencies") {
            await dependencies(store)
            return
        }
        await pagination(store, checkRecovery: CommandLine.arguments.contains("--catalog-pagination-recovery"))
    }

    @MainActor private static func pagination(_ store: WorkspaceStore, checkRecovery: Bool) async {
        func catalog(_ op: String, id: String = "owned") async -> WorkspaceReply<[CatalogSource]> {
            await withCheckedContinuation { continuation in
                store.catalogRequest(["op": op, "id": id], as: [CatalogSource].self) {
                    continuation.resume(returning: $0)
                }
            }
        }
        func source(_ reply: WorkspaceReply<[CatalogSource]>, id: String = "owned") -> CatalogSource {
            guard reply.ok, let row = reply.data?.first(where: { $0.id == id }) else {
                fatalError("Missing configured source: " + id)
            }
            return row
        }

        let initial = await catalog("catalog.list")
        precondition(initial.ok && initial.data?.count == (checkRecovery ? 2 : 1))
        if checkRecovery {
            let secondary = source(initial, id: "secondary")
            precondition(secondary.enabled && secondary.revision < 0 && secondary.entries.isEmpty)
            precondition(secondary.title == "Second configured source")
            let removed = await catalog("catalog.remove", id: "secondary")
            precondition(!source(removed, id: "secondary").enabled)
            let restored = await catalog("catalog.restore", id: "secondary")
            precondition(source(restored, id: "secondary").enabled)
        }

        let updated = source(await catalog("catalog.refresh"))
        precondition(updated.revision == 2 && updated.error.isEmpty)
        precondition(updated.entries.map(\.packageId) == ["alpha", "beta"])
        let broken = await catalog("catalog.refresh")
        precondition(!broken.ok && broken.error == "catalog_page_mismatch")
        let cached = source(await catalog("catalog.list"))
        precondition(cached.revision == 2 && cached.error == "catalog_page_mismatch")
        precondition(catalogReason(cached.error).contains("保留上次验签的目录"))
        precondition(cached.entries.map(\.packageId) == ["alpha", "beta"])
        if checkRecovery {
            let recovered = source(await catalog("catalog.refresh"))
            precondition(recovered.revision == 3 && recovered.error.isEmpty)
            precondition(recovered.entries.map(\.packageId) == ["alpha", "beta", "gamma"])
            let withdrawn = recovered.entries[0].versions[0]
            precondition(!withdrawn.installable && withdrawn.reason == "version_withdrawn")
            precondition(catalogReason(withdrawn.reason).contains("发布者已撤回"))
            let reloaded = await catalog("catalog.list")
            precondition(source(reloaded).error.isEmpty && source(reloaded).revision == 3)
            precondition(source(reloaded, id: "secondary").revision < 0)
            print("PASS macOS WorkspaceStore configured source list, disable/restore, cached pagination error, retry and withdrawal")
        } else {
            print("PASS macOS WorkspaceStore signed pagination, localized mismatch and cached CatalogSource projection")
        }
    }

    @MainActor private static func dependencies(_ store: WorkspaceStore) async {
        func request(_ package: String, _ version: String) async -> WorkspaceReply<CatalogDependencyResult> {
            await withCheckedContinuation { continuation in
                store.catalogRequest(["op": "catalog.planInstall", "source": "owned", "package": package,
                                      "version": version], as: CatalogDependencyResult.self) {
                    continuation.resume(returning: $0)
                }
            }
        }
        let response = await request("root", "1.0.0")
        guard response.ok, case .review(let plan)? = response.data else {
            fatalError("Unable to decode reviewed install plan")
        }
        precondition(plan.items.map(\.package) == ["leaf", "root"])
        precondition(plan.items.allSatisfy { $0.digest.count == 64 } && plan.installed.isEmpty)
        let failure = await request("missing", "2.0.0")
        guard !failure.ok, case .problem(let problem)? = failure.data else {
            fatalError("Unable to decode exact dependency failure")
        }
        precondition(failure.error == "version_missing" && problem.package == "absent")
        print("PASS macOS WorkspaceStore dependency review, digest projection and typed missing-version error")
    }

    @MainActor private static func installReviewedPlan(_ store: WorkspaceStore, mixed: Bool = false) async {
        let root = ["op": "catalog.planInstall", "source": "owned",
                    "package": mixed ? "mixed-theme" : "root", "version": "1.0.0"]
        let preview: WorkspaceReply<CatalogDependencyResult> = await withCheckedContinuation { continuation in
            store.catalogRequest(root, as: CatalogDependencyResult.self) { continuation.resume(returning: $0) }
        }
        guard preview.ok, case .review(let plan)? = preview.data else {
            fatalError("Unable to review native installation plan")
        }
        var confirmation = root
        confirmation["op"] = "catalog.installPlan"
        confirmation["planDigest"] = plan.planDigest
        let install: WorkspaceReply<CatalogPlanInstallation> = await withCheckedContinuation { continuation in
            store.catalogRequest(confirmation, as: CatalogPlanInstallation.self) {
                continuation.resume(returning: $0)
            }
        }
        let packages = mixed ? ["mixed-base", "mixed-theme"] : ["base", "root"]
        precondition(install.ok && install.data?.installed == packages && install.data?.reused == [])
        let skills: WorkspaceReply<[SkillRow]> = await withCheckedContinuation { continuation in
            store.workspaceRequest(["op": "skills.list", "scope": "global", "scopeID": ""],
                                   as: [SkillRow].self) { continuation.resume(returning: $0) }
        }
        precondition(skills.data?.count == (mixed ? 1 : 2) && skills.data?.allSatisfy { !$0.enabled } == true)
        if mixed {
            print("PASS macOS WorkspaceStore exact reviewed mixed native theme and Skill group")
            return
        }
        print("PASS macOS WorkspaceStore exact reviewed batch installation and disabled Skills")
    }

    @MainActor private static func pendingSkillDependency(_ store: WorkspaceStore) async {
        let reply: WorkspaceReply<[SkillRow]> = await withCheckedContinuation { continuation in
            store.workspaceRequest(["op": "skills.list", "scope": "global", "scopeID": ""],
                                   as: [SkillRow].self) { continuation.resume(returning: $0) }
        }
        guard reply.ok, let root = reply.data?.first(where: { $0.package == "root" }) else {
            fatalError("Missing current Skill dependency response")
        }
        precondition(!root.enabled && root.requestedHere && root.dependencyIssue?.package == "base")
        precondition(root.dependencyIssue?.version == "1.0.0")
        print("PASS macOS WorkspaceStore pending Skill preserves explicit intent and exact required version")
    }
}
