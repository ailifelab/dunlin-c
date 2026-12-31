set -eu
R=reports/q23/quota/mac2
D=dunlin-copilot/macos/Sources/DunlinApp
mkdir -p "$R/home" "$R/tmp"
test -f reports/q23/lead/sdk3.ready
export HOME=$PWD/$R/home CFFIXED_USER_HOME=$PWD/$R/home TMPDIR=$PWD/$R/tmp/ DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
sed '/^  static func label/,$d' $D/Agent/QuotaRecovery.swift > $R/PolicyFields.swift
echo '}' >> $R/PolicyFields.swift
swiftc -j 2 -swift-version 5 -parse-as-library -module-cache-path $R/tmp/policy -I $D/../CDesktop -Xcc -I$PWD/include $R/PolicyFields.swift $D/Agent/AgentTurnOutcome.swift $D/Agent/ChatRestart.swift tests/macos_restart_policy.swift build/q23-c/libdunlin-test.dylib -o $R/mac2policy
$R/mac2policy
