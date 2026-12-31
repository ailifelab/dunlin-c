"""原样嵌入生产方法。边界标记变化时停止，避免误测旧快照。"""
from pathlib import Path
root = Path('dunlin-copilot/macos/Sources/DunlinApp/Chat')
g = (root/'ChatGoalView.swift').read_text()
s = (root/'ChatScheduleView.swift').read_text()
def segment(text, a, b):
    start = text.index(a)
    return text[start:text.index(b, start)]
parts = {
    'GOAL': segment(g,'struct GoalComposerRequest:', 'struct ChatGoalButton:'),
    'EDIT': segment(g,'  private var canCreate:', '  var body: some View'),
    'SAVE': segment(g,'  private func create()','  private func restoreDraft()'),
    'SCHEDULE': segment(s,'private enum ScheduleKind:', 'struct ChatScheduleButton:'),
    'CHANGE': segment(s,'  private func toggle(', '  private func change(')
}
template = Path('tests/q23-schedule/Driver.swift').read_text()
for key, code in parts.items():
    assert template.count('// '+key+'\n') == 1
    template = template.replace('// '+key+'\n', code)
print(template)
