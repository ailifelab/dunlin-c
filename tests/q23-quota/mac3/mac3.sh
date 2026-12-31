set -eu
R=reports/q23/quota/mac3
T=tests/q23-quota/mac3
D=dunlin-copilot/macos/Sources/DunlinApp
mkdir -p $R/home $R/tmp $R/build
export HOME=$PWD/$R/home CFFIXED_USER_HOME=$PWD/$R/home TMPDIR=$PWD/$R/tmp/ DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
A="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
test -f reports/q23/lead/mac3.ready
test -f reports/q23/lead/sdk5.ready
swiftc $R/host.o $R/AppKit.o "$A/Dunlin Copilot.debug.dylib" -Xlinker -rpath -Xlinker "$A" -o $R/mac3host
otool -L $R/mac3host
