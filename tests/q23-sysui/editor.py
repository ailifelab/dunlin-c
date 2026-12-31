"""生产编辑器的字段与异步回调，私有模型引用和内存钥匙库。"""
from pathlib import Path
import sys
folder=Path(__file__).parent
root=Path('dunlin-copilot/macos/Sources/DunlinApp')
def part(s,a,b):
    start=s.index(a)
    return s[start:s.index(b,start)]
provider=(root/'Providers/ProviderSettingsView.swift').read_text()
config=(root/'Providers/ProviderConfigurationView.swift').read_text()
cred=(root/'Platform/CredentialAndCallbacks.swift').read_text()
fixture=Path('tests/macos_credential_lifecycle.swift').read_text()
vault=fixture[:fixture.index('let directory =')]+part(cred,'enum ModelCredentialError:', 'func withAgentModelVault')+part(cred,'private func readModelVaultItem','private final class CredentialReadContext')
methods=part(provider,'  private var secretChanged:', '  private var credentialTarget:')+part(provider,'  private var credentialConflict:', '  private func editSecret(')+part(provider,'  private func loadSecret()', '  private func save(allowInteraction:')
source=(folder/'Editor.swift').read_text().replace('// VAULT',vault).replace('// EDITOR',methods).replace('// SECRET',part(config,'  static func replacesSecret(', '  // 对同一服务'))
assert 'import LocalAuthentication' not in source and 'SecItemCopyMatching' not in source
(Path(sys.argv[1])/'Test.swift').write_text(source)
if sys.argv[2]=='Cancel':
    start=source.index('  func test() async {')+len('  func test() async {')
    end=source.index('\n  }\n}\n@main struct Test',start)
    source=source[:start]+'\n'+(folder/'Cancel.swift').read_text()+source[end:]
    (Path(sys.argv[1])/'Test.swift').write_text(source)
