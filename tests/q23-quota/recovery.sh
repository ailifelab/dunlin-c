set -eu
R=reports/q23/quota
T=tests/q23-quota
D=dunlin-copilot/macos/Sources/DunlinApp
mkdir -p $R/home $R/tmp $R/build
export HOME=$PWD/$R/home CFFIXED_USER_HOME=$PWD/$R/home TMPDIR=$PWD/$R/tmp/ DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
cc -c "$T/AppKit.m" -o "$R/AppKit.o"
A="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
test -f reports/q23/lead/mac1.ready
test -f reports/q23/lead/sdk1.ready
sed 's/@main struct DunlinApp/struct DunlinApp/' $D/App/App.swift >$R/App-recovery.swift
set -- $(find $D -name '*.swift' ! -name App.swift) $R/App-recovery.swift tests/macos_chat_restart.swift
shasum -a 256 "$@" "$A/Dunlin Copilot.debug.dylib" build/q23-a/libdunlin-test.dylib >$R/recovery-inputs.sha256
swiftc -j 3 -whole-module-optimization -c -swift-version 5 -parse-as-library -module-cache-path $R/tmp/verified -I $D/../CDesktop -Xcc -I$PWD/include "$@" -o $R/recovery.o
swiftc $R/recovery.o $R/AppKit.o "$A/Dunlin Copilot.debug.dylib" -Xlinker -rpath -Xlinker "$A" -o $R/recovery
shasum -a 256 $R/recovery
shasum -c $R/recovery-inputs.sha256
