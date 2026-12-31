set -euC
[ "$(uname -s)" = Darwin ]
p=tests/q23-sysui
d=reports/q23/sysui
l=reports/q23/lead
out="$d/$1"
mkdir -p "$out"
t=$(mktemp -d /private/tmp/i04.XXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME="$t" CFFIXED_USER_HOME="$t" TMPDIR="$t"
exec > "$out/check.log" 2>&1
lib=$(head -1 "$d/inputs.before"|cut -c67-)
(cd "$(dirname "$lib")/.."; grep -E '^[0-9a-f]{64}  ' "$OLDPWD/$l/mac2.ready" | shasum -a 256 -c -)
shasum -a 256 -c "$l/sdk3.ready"
python3 -B - "$lib" "$out" <<'PY'
from pathlib import Path
import sys,json,hashlib
lib,out=map(Path,sys.argv[1:])
l=Path("reports/q23/lead")
m=json.loads((l/'mac2-before.json').read_text())
after=json.loads((l/"mac2-after.json").read_text())
assert all(after.get(k)==v for k,v in m.items())
print("additional paths",sorted(after.keys()-m.keys()))
paths=[Path(line[66:]) for line in Path('reports/q23/sysui/inputs.before').read_text().splitlines()]
paths.extend(map(Path,['tests/macos_chat_settings.py','dunlin-copilot/macos/Sources/DunlinApp/Providers/ProviderConfigurationView.swift','include/dunlin/knowledge.h','include/dunlin/identity.h','build/q23-c/libdunlin-test.dylib']))
paths.extend(sorted(Path('tests/q23-sysui').glob('*.*')))
paths.extend(l/n for n in ['mac2.ready','sdk3.ready','mac2-before.json','mac2-after.json'])
with (out/'inputs.sha256').open('x') as f:
 for p in paths:
  h=hashlib.sha256(p.read_bytes()).hexdigest()
  if p==lib: assert h+'  MacOS/'+p.name in (l/'mac2.ready').read_text()
  if str(p).startswith(('dunlin-copilot/','include/')): assert m.get(str(p))==h,p
  print(h,'',p,file=f)
PY
shift
for mode do
  case "$mode" in Editor|Cancel|Race) script=fix;; Capture|System|Vault) script=run;; *) exit 2;; esac
  sed -E "s@(inputs.before|fix-inputs.sha256)@${out##*/}/inputs.sha256@g" "$p/$script.sh" > "$t/$mode.sh"
  bash "$t/$mode.sh" "${out##*/}/$mode" "$mode"
  grep '^PASS' "$out/$mode.log"
done
