from run import debug,bundle
"""从本次源文件提取正式方法，按源文件和片段记录摘要，避免复写业务规则。"""
from run import repo,out,sha,sdk
import hashlib,subprocess,shlex

app=repo/'dunlin-copilot/macos/Sources/DunlinApp'
def source(name):
    p=app/(name+'.swift')
    print('source',sha(p),p.relative_to(repo))
    return p.read_text()

def section(s,a,b=None):
    i=s.index(a)
    j=s.index(b,i+len(a)) if b else len(s)
    code=s[i:j]
    print('section',hashlib.sha256(code.encode()).hexdigest(),a,'→',b)
    return code+chr(10)

m=source('Providers/Models')
media=source('Platform/Media/MediaViews')
w=source('Workspace/WorkspaceStore')
identity=source('Platform/IdentityStore').split('  func selectSettledIdentity(',1)[1]
proj=source('Workspace/ProjectStore')
chat=source('Workspace/ChatWorkspaceView')
views=source('Workspace/ProjectViews')
remote=source('Settings/RemoteHostsSettingsView')
web=source('Settings/WebSearchSettingsView')
appearance=source('App/AppearanceStore')
general=source('Settings/GeneralSettingsView')
src=(repo/'tests/q23-settings/Host.swift').read_text().replace('  let directory: URL','  var directory: URL')
src=src.replace('  // STORE', (repo/'tests/q23-settings/Legacy.swift').read_text()+'\n  // STORE')
src=src.replace('    await s.run(phase)','''    if phase.hasPrefix("legacy") {
      s.legacy(phase, catalog: Native(raw:cat))
      s.queue.sync { dc_close(s.handle!.raw) }
      dc_identity_close(cat)
      print("PASS",phase)
      return
    }
    await s.run(phase)''')
src=src.replace('      query="命令"', '      precondition(ProjectFilter(query:"项目",policy:"readOnly",model:"m0",available:true).matches(project("proj")))\n      precondition(!ProjectFilter(policy:"noTools").matches(project("proj")))\n      print("PASS A12 组合筛选")\n      query="命令"')
sections={
 'SWITCH_READ':section(identity,'      let saved = self.decode(dc_read_macos_preferences(', '      guard let registry'),
 'SWITCH_SELECT':section(identity,'      let request = "{', '      guard let result, result.ok'),
 'SWITCH_APPLY':section(identity,'        self.profileID = saved?', '        self.acceptConfiguration')+
    section(identity,'        self.theme = saved?', '        self.knowledgePage =')+
    section(identity,'        self.showReasoning = saved?', '        self.pluginPages =')+
    section(identity,'        self.contextPreferences = saved?', '        self.busy = false'),
 'TYPES':'import CryptoKit\nimport AppKit\ntypealias NativeStoreReference=Native\n'+section(views,'struct ProjectFilter:', 'struct ProjectsView:')+section(views,'struct ChatCleanupPreview:', 'struct ChatCleanupView:')+section(proj,'enum ProjectRemovalMode:', 'extension WorkspaceStore {')+section(m,'struct DesktopIdentity:', 'struct Message:')+section(appearance,'struct InstalledTheme:', 'struct PluginPresentation:')+source('Settings/GeneralPreferences')+section(media,'struct MediaPreferences:', 'struct MediaCallRecord:')+
    section(m,'struct ContextPreferences:', '  func request(for p:ModelProfile')+'}\n'+
    section(m,'struct KnowledgePreferences:', 'struct DesktopIdentity:')+
    section(chat,'struct ChatWorkspaceReview:', 'extension WorkspaceStore')+
    section(remote,'private struct RegisteredRemoteHost:', 'struct RemoteHostsSettingsView:')+
    section(web,'private struct WebSearchUpdate','struct WebSearchSettingsView')+
    section(general,'enum PreferenceSnapshot:','struct PreferenceReadback:'),
 'STORE':section(appearance,'  func refreshThemes()', '\n}')+section(w,'  private func restoreDesktopSettings()', '  private func startDesktopPolling()')+
    section(w,'  func saveSettings()', '  func reload(refreshMessages:')+
    section(proj,'  func invalidateProjectContent()', '  func browseProjects()')+
    section(proj,'  func saveProject(', '  func removeProject(')+
    section(proj,'  func updateChat(', '  func editDraft(')+
    section(proj,'  func restoreChatMetadata(', '  func acknowledgeProjectReference(')+
    section(proj,'  func acknowledgeProjectReference(', '\n}')+
    section(chat,'  var canChooseChatWorkspace','  func chooseChatWorkspace')+section(chat,'  func clearChatWorkspace()', '\n}')+
    section(proj,'  nonisolated func projectRemovalReview(', '  func updateChat(')+
    '  func matches(_ project:ProjectRecord)->Bool { ProjectFilter(query:query).matches(project) }',
 'REFERENCE':section(w,'    let explicitReferences =', '    let projectTurn ='),
 'DELETE':"""let reply = queue.sync {
      let review=projectRemovalReview(handle!,currentIdentity!.id,current)!
      return applyProjectRemoval(handle!,currentIdentity!.id,review,.delete)!
    }
    precondition(reply.ok)
    if let removed=reply.data {""",
 'REMOTE':section(remote,'  private func load(focus:', '\n}')+section(remote,'  private func save()','\n}'),
 'WEB':section(web,'  private func refresh()', '\n}'),
}
for name,code in sections.items():
    marker='// '+name
    assert src.count(marker)==1
    src=src.replace(marker,code)
path=out/'Host.generated.swift'
path.write_text(src)
binary=out/'.work/Host'
cmd=['swiftc','-swift-version','5','-parse-as-library','-I',str(app.parent/'CDesktop'),'-Xcc','-Iinclude',str(path),str(debug),'-Xlinker','-rpath','-Xlinker',str(bundle),'-o',str(binary)]
print(sha(path),shlex.join(cmd),flush=True)
subprocess.run(cmd,check=True)
print('host',sha(binary))
