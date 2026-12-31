#!/bin/bash
# 仅编译未改动的回调、展示分支和数据类型。独立宿主接管窗口展示以便核对请求。
set -eu
umask 077
p="${DUNLIN_PAIR_HOSTS:-$PWD/build/tool2}"
[[ "$p" == "$PWD/build/"* && "$p" != */../* && ! -L "$p" ]] || exit 2
export DUNLIN_PAIR_HOSTS="$p"
export HOME="$p/home" TMPDIR="$p/tmp" XDG_CONFIG_HOME="$p/config" XDG_DATA_HOME="$p/data" CLANG_MODULE_CACHE_PATH="$p/cache" SWIFT_MODULECACHE_PATH="$p/swiftcache" JSON_C_PREFIX=/opt/homebrew/opt/json-c MAKEFLAGS=-j4
s=dunlin-copilot/macos/Sources
a=$s/DunlinApp
lib=$p/libdunlin-test.dylib
if [[ ${PAIR_LATEST:-0} == 1 ]]; then lib="$p/latest/libdunlin-test.dylib"; test -f "$lib"; fi
if [[ -n ${PAIR_LIBRARY:-} ]]; then lib="$PAIR_LIBRARY"; test -f "$lib"; fi
unset PYTHONOPTIMIZE

mkdir -p "$HOME" "$TMPDIR" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME"
if [[ ! -f "$lib" ]]; then
  python3 -B scripts/build-desktop-test-macos.py "$p" --local-test-deps
fi
# 反复执行时只复用本目录的测试库，测试用身份和回调提取文件每次新建。
work=$(mktemp -d "$TMPDIR/pair.XXXXXXXX")
sh tests/macos_approval_wait.sh "$lib" "$work/wait"
cc -D_DARWIN_C_SOURCE -std=c11 -O2 -Iinclude -I/opt/homebrew/opt/json-c/include -Idesktop -Wl,-dead_strip tests/macos_pair_hosts.c "$lib" /opt/homebrew/opt/json-c/lib/libjson-c.a -o "$p/cli"
mkdir "$work/root"
"$p/cli" "$work/root" </dev/null
python3 -B tests/macos_pair_hosts.py
view=$a/Agent/AgentCollaborationView.swift
{
  echo 'import SwiftUI
import CDesktop'
  sed -n '/^struct AgentJob: /,/^}/p; /^struct AgentJobOrigin:/,/^}/p; /^final class AgentApprovalOrigin:/,/^}/p; /^final class AgentApprovalRequest:/,/^}/p' "$view"
  sed -n '/^func childAgentSummary(/,/^}/p' "$a/Agent/AgentActivity.swift"
  echo 'extension Host {
  func attach(_ job: AgentJob, _ box: Callbacks) -> dc_hooks {
    let epoch = identityEpoch
    let approvalOrigin = AgentApprovalOrigin()
    agentWorkers[job.id] = box'
  sed -n '/^    box.event = {name,text in/,+1p; /^      if name == "agent.children" || name == "agent.children.states" {/,/^      }$/p' "$view"
  echo '    }'
  sed -n '/^    box.approve = {tool,args in/,/^    }$/p; /var hooks=dc_hooks(user:Unmanaged.passUnretained(box)/,/},cancelled:.*isCancelled()/p' "$view"
  echo '    return hooks
  }
}'
} >"$p/Pair.swift"
swiftc -swift-version 5 -parse-as-library -I"$s/CDesktop" -Xcc -Iinclude "$work"/wait/{Callbacks,Audit,Turn}.swift "$a/Agent/GrantCancellation.swift" "$p/Pair.swift" tests/macos_pair_hosts.swift "$a/App/AppLanguage.swift" "$work/wait/macos_language.o" "$lib" -o "$p/ui"
"$p/ui"
