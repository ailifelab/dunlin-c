import Foundation
AppLanguage.shared.apply("zh-Hans")
var labels = [String]()
while let line = readLine() { labels.append(childAgentSummary(line)!) }
precondition(labels.count == 6 && labels[2] == "子智能体共 2 · 运行中 1 · 等待 1")
precondition(labels[5] == "子智能体共 2 · 运行中 0 · 完成 1 · 待核实 1")
precondition(childAgentSummary("{}") == nil)
print(labels.joined(separator:"\n"))
precondition(childAgentSummary("[\"waiting\",\"running\"]") == "子智能体共 2 · #1 等待 · #2 运行中")
precondition(childAgentSummary("[\"other\"]") == nil)
