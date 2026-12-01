import AppKit
import CDesktop
import Foundation

@main struct NativeOurFreeModelCheck {
    @MainActor static func main() {
        let file = URL(fileURLWithPath: ProcessInfo.processInfo.arguments[1])
        let (status, imported) = OurFreeModelConnection.read(file, address: nil)
        guard status == DC_OFM_OK, let imported else { fatalError("Native settings import failed") }
        var provider = ProviderProfile()
        provider.endpoint = imported.endpoint
        provider.protocolName = "chat"
        provider.authentication = "bearer"
        let profile = provider.applying(to: ModelProfile())
        let models = fetchNativeModelInventory(profile: profile, directory: file.deletingLastPathComponent(),
            secret: imported.key, cancellation: Callbacks())
        precondition(models?.ok == true)
        precondition(Set(models?.models?.map(\.id) ?? []) == ["owned-chat", "owned-second"])
        let (refusal, invalid) = OurFreeModelConnection.read(file, address: "https://example.invalid/v1")
        precondition(refusal == DC_OFM_ADDRESS_INVALID && invalid == nil)
        print("PASS native Swift import and existing provider inventory through the real local listener")
    }
}
