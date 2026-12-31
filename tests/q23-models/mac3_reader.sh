set -- --check
source tests/q23-models/mac3_sdk5.sh
mac="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
shasum -a 256 tests/q23-models/{mac3_reader.sh,preferences.py}
python3.12 -IBu tests/q23-models/preferences.py "$mac/Dunlin Copilot.debug.dylib" "$base"
