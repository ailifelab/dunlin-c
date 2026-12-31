"""只抽取生产操作与回执，视图状态由夹具持有，保留生成源码供审计。"""
import sys
from pathlib import Path

src, out = map(Path, sys.argv[1:])
v = (src/'Knowledge/KnowledgeView.swift').read_text()
i = (src/'Knowledge/LocalIndexControls.swift').read_text()
w = (src/'Workspace/WorkspaceStore.swift').read_text()


def part(text, a, b):
    at = text.index(a)
    return text[at:text.index(b, at + len(a))]


def line(text, start):
    return part(text, start, '\n')


base = '''import Foundation
import CDesktop
struct WorkspaceReply<T: Decodable>: Decodable {
  let ok:Bool, error:String?, data:T?
}
enum ModelCredentialError: Error { case unavailable }
func readCredential(_ key:String, allowInteraction:Bool) -> Result<String?, ModelCredentialError> {
  .success(ProcessInfo.processInfo.environment["Q23_FAKE"])
}
''' + part(w, 'final class NativeStoreReference', 'final class NativeIdentityReference')
(out/'Base.swift').write_text(base)
pieces = {
    'GRAPH':part(v,'struct KnowledgeGraphNode:', 'private struct KnowledgeGraphBrowser:'),
    'TYPES':part(v, 'struct KnowledgePage:', 'extension WorkspaceStore'),
    'DECODE':part(w,'  nonisolated func decode<T:', '  func reload('),
    'CALL':part(v,'extension WorkspaceStore','  func remember(') + '}',
    'INDEX':part(i,'extension WorkspaceStore','  func saveLocalIndexCredential')+part(i,'  func pollLocalIndex()', 'struct LocalIndexControls:'),
    'MAINT':part(i,'private struct VectorUsage','private struct VectorMaintenanceView'),
    'ENABLE':part(i,'  private var valid:', '\n}\n\nprivate struct VectorUsage'),
    'MEMORY':part(v,'  private func save(){\n    busy=true;var r:', '\n}'),
    'POLICY':part(v,'  private func readSourcePolicy()', '  @State private var moving:'),
    'SEARCH':part(v,'  private func searchPage(', '  private func change('),
    'READ':part(v,'  private func invalidateSource()', '  var body: some View {'),
    'BLOCKED':part(v,'name.isEmpty||text.isEmpty||text.utf8.count>262144',')'),
    'ADD':line(v,'busy=true;store.knowledgeRequest(["op":"knowledge.add"')[:-1],
    'MOVE':part(v,'store.knowledgeRequest(["op":"knowledge.move"', '\n        }.buttonStyle'),
    'REINDEX':part(v,'store.knowledgeRequest(["op":"knowledge.reindex"', '\n        }.accessibility'),
    'REMOVE':line(v,'store.knowledgeRequest(["op":item.kind=="memory"')[:-1],
    'CHANGE':line(v,'  private func change(_ item:'),
    'EDGES':part(v,'store.knowledgeRequest(["op":"graph.neighbors"', '\n        }\n      }'),
    'SUBJECTS':line(v,'  private func loadSubjects()'),
    'LOAD':line(v,'  private func load(more:'),
}
template = Path(__file__).with_name('Harness.swift').read_text()
for key, code in pieces.items():
    assert template.count('/*'+key+'*/') == 1
    template = template.replace('/*'+key+'*/', code)
(out/'Probe.swift').write_text(template)
