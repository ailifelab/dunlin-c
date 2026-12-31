set -eu
umask 077
t=$(mktemp -d /private/tmp/q23-skills.XXXXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME=$t TMPDIR=$t CFFIXED_USER_HOME=$t XDG_DATA_HOME=$t XDG_CACHE_HOME=$t XDG_CONFIG_HOME=$t CLANG_MODULE_CACHE_PATH=$t/cache NO_PROXY=127.0.0.1,localhost,::1
app="/Users/$(/usr/bin/id -un)/Library/Developer/Xcode/DerivedData/DunlinCopilot-gavzkqymwvtxlgekbndwqoaqdeya/Build/Products/Debug/Dunlin Copilot.app/Contents/MacOS"
cli="$app/dunlin"
lib="$PWD/build/q22-h/libdunlin-test.dylib"
d=tests/q23-skills
uname -sm
sw_vers
shasum -a 256 "$cli" "$app/Dunlin Copilot" "$app/Dunlin Copilot.debug.dylib" "$lib" build/desktop/xcode-Debug/dunlin
python3 -IBu "$d/cli.py" "$cli" "$lib" "$@"
shasum -a 256 "$cli" "$lib" build/desktop/xcode-Debug/dunlin
