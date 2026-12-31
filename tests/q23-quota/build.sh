set -eu
R=reports/q23/quota
T=tests/q23-quota
D=dunlin-copilot/macos/Sources/DunlinApp
test -f reports/q23/lead/mac1.ready
test -f reports/q23/lead/sdk1.ready
mkdir -p "$R/home" "$R/tmp"
export HOME=$PWD/$R/home CFFIXED_USER_HOME=$PWD/$R/home TMPDIR=$PWD/$R/tmp/ DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
# 私有入口替换应用主函数，保留 AppDelegate 和其他产品实现。
sed 's/@main struct DunlinApp/struct DunlinApp/' "$D/App/App.swift" >"$R/tmp/App.swift"
cat "$T/Host.swift" >"$R/tmp/Fixture.swift"
sed -n '/^private func checkQuotaTiming/,$p' tests/macos_chat_restart.swift >>"$R/tmp/Fixture.swift"
cc -c "$T/AppKit.m" -o "$R/AppKit.o"
swiftc -j 3 -whole-module-optimization -c -swift-version 5 -parse-as-library -module-cache-path "$R/tmp/verified" -I "$D/../CDesktop" -Xcc "-I$PWD/include" $(find "$D" -name '*.swift' ! -name App.swift) "$R/tmp/App.swift" "$R/tmp/Fixture.swift" -o "$R/host.o"
sh "$T/mac1.sh"
