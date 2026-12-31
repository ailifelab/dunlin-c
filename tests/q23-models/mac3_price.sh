# 原包只做拒绝路径，确认后的目录请求由私有重链程序在传输边界截获。
set -- --check
source tests/q23-models/mac3_sdk5.sh
mac="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
shasum -a 256 tests/q23-models/{mac3_price.sh,price.py} tests/cli_desktop_pricing.py dunlin-command/src/{desktop_providers.c,desktop_models.inc}
python3.12 -IBu tests/q23-models/price.py "$mac/dunlin" "$PWD/build/q23-e/libdunlin-test.dylib" "$base"
