"""只链接实际 Swift 回调和进程内替身。未导入平台密钥库实现，运行前检查系统符号。"""
from pathlib import Path
import os,re,sys,subprocess,tempfile
from macos_quiet_vault import root,audited
from macos_language_support import language_bridge, SIMPLIFIED
assert __debug__ and sys.platform=='darwin'
app=root/'dunlin-copilot/macos/Sources/DunlinApp'
def part(text,start,end):
    i=text.index(start)
    return text[i:text.index(end,i)]
platform=(app/'Platform/CredentialAndCallbacks.swift').read_text()
deep=(app/'Providers/DeepSeekAccountView.swift').read_text()
plan=(app/'Providers/PlanAccountView.swift').read_text()
mock=(root/'tests/macos_credential_lifecycle.swift').read_text()
with tempfile.TemporaryDirectory(prefix='quiet-swift-') as tmp:
    os.environ.update(HOME=tmp,CFFIXED_USER_HOME=tmp,TMPDIR=tmp)
    languages=language_bridge(Path(tmp))
    src=Path(tmp)/'main.swift'
    src.write_text('\n'.join([
        'import Foundation\nimport Security\nfinal class LAContext: NSObject { var interactionNotAllowed = false }',
        mock[:mock.index('let directory = URL(')],
        part(platform,'enum ModelCredentialError:', 'func withAgentModelVault'),
        part(platform,'private func readModelVaultItem(', 'func modelCredential('),
        part(platform,'func writeCredential(', '// File previews'),
        part(plan,'private let silentPlanVault', 'struct PlanAccountState:'),
        part(deep,'private let silentDeepSeekVault','func rejectDeepSeekCredential('),
        (root/'tests/macos_quiet_copilot.swift').read_text()]))
    binary=Path(tmp)/'swift-policy'
    subprocess.run(['swiftc','-swift-version','5','-warnings-as-errors',src,*languages,'-o',binary],check=True)
    audited(binary)
    subprocess.run([binary,*SIMPLIFIED],check=True,timeout=12)

    # 直接截取生产按钮动作，覆盖取消、身份变化、配置变化和同一确认重复使用的风险。
    editor=(app/'Providers/ProviderSettingsView.swift').read_text()
    provider=part(editor,'  private var credentialMaintenancePending:', '  private var hasActiveCredentialDependents:')
    # 以按钮的稳定标识定位，保留生产取词调用和确认期间的全部守卫。
    marker='}.accessibilityIdentifier("deepseek.account.migrateStored")'
    assert deep.count(marker)==1
    prefix=deep.split(marker)[0]
    buttons=list(re.finditer(r'(?m)^[ \t]*Button\(appText\("[a-z0-9_.-]+"\)\) \{',prefix))
    login=prefix[buttons[-1].end():]
    assert 'NSAlert()' in login and 'migrateStoredAccount: true' in login
    template=(root/'tests/macos_quiet_confirmation.swift').read_text()
    src.write_text(template.replace('// PROVIDER',provider).replace('// LOGIN',login))
    binary=Path(tmp)/'confirmation'
    subprocess.run(['swiftc','-parse-as-library','-swift-version','5','-warnings-as-errors',src,*languages,'-o',binary],check=True)
    audited(binary)
    subprocess.run([binary,*SIMPLIFIED],check=True,timeout=12)
