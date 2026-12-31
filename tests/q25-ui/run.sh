#!/bin/bash
set -euo pipefail
umask 077
t=$(mktemp -d /private/tmp/q25-ui.XXXXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME="$t" CFFIXED_USER_HOME="$t" TMPDIR="$t" CLANG_MODULE_CACHE_PATH="$t/cache"
a=dunlin-copilot/macos/Sources/DunlinApp
swiftc --version
sw_vers
swiftc -frontend -parse "$a/Agent/AgentTurnOutcomeView.swift" "$a/Workspace/WorkspaceStore.swift"
# 只提取队列提示属性，避免启动应用或引入工作区服务。
{
  echo 'struct QueueHost {
    struct Chat { let id = "chat"; var lastStatus: String? }
    struct Issue { let message: String }
    var selectedChat: Chat? = Chat()
    var selectedChatBusy = false, needsUnknownEffectReview = false, followupsAwaitRecovery = false
    var chatRunIssues = [String: Issue]()'
  sed -n '/^  var followupPauseReason:/,/^  }$/p' "$a/Workspace/WorkspaceStore.swift"
  echo '}'
} > "$t/Queue.swift"
swiftc -O -whole-module-optimization -I "$a/../CDesktop" -Xcc -Iinclude -module-cache-path "$t/cache" \
  "$a/Agent/AgentTurnOutcome.swift" "$t/Queue.swift" tests/q25-ui/main.swift -o "$t/check"
"$t/check"
# 只做类型检查，不实例化视图，不接触系统剪贴板。
{
  echo 'import SwiftUI'
  sed -n '/^struct ChatCopyButton:/,/^}/p' "$a/Chat/ChatContentView.swift"
  echo 'struct NoticeCheck: View {
    let outcome: AgentTurnOutcome
    var body: some View { VStack {'
  sed -n '/^        Text(verbatim: outcome.text)/,/chat.outcome.copy/{ /^      }$/!p; }; /if let detail = outcome.visibleDetail/,/^      }$/p' "$a/Agent/AgentTurnOutcomeView.swift"
  echo '} } }'
} > "$t/Notice.swift"
grep -Fq 'ChatCopyButton(text: outcome.text,' "$t/Notice.swift"
grep -Fq 'if let detail = outcome.visibleDetail' "$t/Notice.swift"
swiftc -typecheck -I "$a/../CDesktop" -Xcc -Iinclude -module-cache-path "$t/cache" \
  "$a/Agent/AgentTurnOutcome.swift" "$t/Notice.swift"
echo 'PASS SwiftUI 正文、复制按钮及详情类型检查'
