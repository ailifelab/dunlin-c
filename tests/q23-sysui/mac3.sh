set -euC
[ "$(uname -s)" = Darwin ]
p=tests/q23-sysui
d=reports/q23/sysui
l=reports/q23/lead
out="$d/$1"
mkdir "$out"
t=$(mktemp -d /private/tmp/i04.XXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME="$t" CFFIXED_USER_HOME="$t" TMPDIR="$t"
exec > "$out/check.log" 2>&1
lib=$(head -1 "$d/inputs.before"|cut -c67-)
(cd "$(dirname "$lib")/.."; grep -E '^[0-9a-f]{64}  ' "$OLDPWD/$l/mac3.ready" | shasum -a 256 -c -)
shasum -a 256 -c "$l/sdk5.ready"
python3 -B - "$lib" "$out" <<'PY'
from pathlib import Path
import sys,json,hashlib
lib,out=map(Path,sys.argv[1:])
l=Path("reports/q23/lead")
m=json.loads((l/'mac3-before.json').read_text())
after=json.loads((l/"mac3-after.json").read_text())
assert all(after.get(k)==v for k,v in m.items())
print("additional paths",sorted(after.keys()-m.keys()))
paths=[Path(line[66:]) for line in Path('reports/q23/sysui/inputs.before').read_text().splitlines()]
paths.extend(map(Path,['tests/macos_chat_settings.py','dunlin-copilot/macos/Sources/DunlinApp/Providers/ProviderConfigurationView.swift','include/dunlin/knowledge.h','include/dunlin/identity.h','build/q23-e/libdunlin-test.dylib']))
paths.extend(sorted(Path('tests/q23-sysui').glob('*.*')))
paths.extend(l/n for n in ['mac3.ready','sdk5.ready','mac3-before.json','mac3-after.json'])
with (out/'inputs.sha256').open('x') as f:
 for p in paths:
  h=hashlib.sha256(p.read_bytes()).hexdigest()
  if p==lib: assert h+'  MacOS/'+p.name in (l/'mac3.ready').read_text()
  if str(p).startswith(('dunlin-copilot/','include/')): assert m.get(str(p))==h,p
  print(h,'',p,file=f)
PY
sdk="$PWD/build/q23-e/libdunlin-test.dylib"
export CLANG_MODULE_CACHE_PATH="$t/cache"
printf '#include "dunlin/knowledge.h"\n#include "dunlin/identity.h"\n' > "$t/bridge.h"
cp "$p/Editor.swift" "$p/editor.py" "$t/"
cp "$p/Boundary.swift" "$t/Cancel.swift"
for mode in Editor Cancel Race Boundary Capture System Vault; do
  dir="$t/$mode"
  mkdir "$dir"
  case "$mode" in
    Boundary) python3 -B "$t/editor.py" "$dir" Cancel;;
    Editor|Cancel|Race) python3 -B "$p/editor.py" "$dir" "$mode"
      if [ "$mode" = Race ]; then python3 -B "$p/extend.py" "$dir/Test.swift"; fi;;
    *) python3 -B "$p/assemble.py" "$dir" "$mode";;
  esac
  shasum -a 256 -c "$out/inputs.sha256"
  for kind in mac3 sdk5; do
    case "$kind" in mac3) dylib="$lib";; sdk5) dylib="$sdk";; esac
    home="$dir/$kind"
    mkdir -m 700 "$home" "$home/domain"
    log="$out/$kind-$mode.log"
    {
      date -u
      echo "$mode $kind"
      swiftc -module-name I04 -swift-version 5 -parse-as-library -target arm64-apple-macosx26.0 -module-cache-path "$t/cache" -I include -import-objc-header "$t/bridge.h" "$dir/Test.swift" "$dylib" -Xlinker -rpath -Xlinker "$(dirname "$dylib")" -o "$home/test"
      shasum -a 256 "$dir/Test.swift" "$home/test" "$dylib"
      otool -L "$home/test" | grep -F "$(basename "$dylib")"
      nm -u "$home/test" > "$home/imports"
      if grep -E 'SCContentSharingPicker|SCScreenshotManager|NSPasteboard|SecItem|Authorization(Create|CopyRights|Free)|LAContext|UNUserNotificationCenter|AVCaptureDevice|_dc_macos_.*vault|_dc_account_|_dc_run' "$home/imports"; then exit 4; fi
      echo 'PASS direct import check'
      (cd "$home"; env -i PATH=/usr/bin:/bin HOME="$home" TMPDIR="$home" CFFIXED_USER_HOME="$home" ./test "$home/domain")
      echo PASS-END
    } > "$log" 2>&1
    echo "$kind $mode"
    grep '^PASS' "$log"
  done
done
shasum -a 256 -c "$out/inputs.sha256"
echo PASS-ALL
