case "$1" in
  budget|edge|reader) job="$1";;
  *) exit 64;;
esac
set -- --check
source tests/q23-models/mac2_sdk3.sh
mac="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
t=tests/q23-models
lib="$PWD/build/q23-c/libdunlin-test.dylib"
shasum -a 256 "$t"/{extra.sh,signed_budget.py,edge.py,preferences.py} tests/cli_q21_gap.py tests/q21-parity/fixture.py
case "$job" in
  budget) python3.12 -IBu "$t/signed_budget.py" "$mac/dunlin" "$lib";;
  edge) python3.12 -IBu "$t/edge.py" "$mac/dunlin" "$lib" "$base";;
  reader) python3.12 -IBu "$t/preferences.py" "$mac/Dunlin Copilot.debug.dylib" "$base";;
esac
