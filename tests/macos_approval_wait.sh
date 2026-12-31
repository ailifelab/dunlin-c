#!/bin/sh
# Run from the checkout with an isolated test dylib and a new temporary output.
set -eu
lib=$1
out=$2
mkdir -m 700 "$out"
sources=dunlin-copilot/macos/Sources
app=$sources/DunlinApp
# 审批说明和主应用共用同一份编译后的词表，独立宿主不读取用户设置。
python3 -B -c 'import sys; from pathlib import Path; sys.path.insert(0, "tests"); from macos_language_support import language_bridge; language_bridge(Path(sys.argv[1]))' "$out"
sed '/^enum ModelCredentialError:/,$d' "$app/Platform/CredentialAndCallbacks.swift" >"$out/Callbacks.swift"
sed '/^@MainActor private final class ApprovalWindow:/,$d' "$app/Agent/ToolApprovalPanel.swift" >"$out/Turn.swift"
sed -n '/^struct ToolApprovalAudit:/,/^}/p' "$app/Providers/Models.swift" >"$out/Audit.swift"
swiftc -swift-version 5 -parse-as-library -I"$sources/CDesktop" -Xcc -Iinclude \
    "$out/Callbacks.swift" "$out/Turn.swift" "$out/Audit.swift" "$app/Agent/GrantCancellation.swift" \
    tests/macos_approval_wait.swift "$app/App/AppLanguage.swift" "$out/macos_language.o" "$lib" -o "$out/probe"
"$out/probe"
