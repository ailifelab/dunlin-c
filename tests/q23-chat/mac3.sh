#!/bin/bash
set -euo pipefail
umask 077
tag=${1:?}
[[ "$tag" =~ ^[a-z0-9_-]+$ ]]
out="$PWD/reports/q23/chat/mac3/$tag"
mkdir -p "${out%/*}"
mkdir "$out"
mkdir "$out/fix"
exec > "$out/run.log" 2>&1
date -u
# 复用原脚本，只替换库、日志和隔离目录。短路径避免本地 IPC 名称超限。
export OUT="$out"
sed -e 's@build/q22-h@build/q23-e@' -e 's@W="$R/.work"@W="$R/.mac3"; R="$OUT"@' tests/q23-chat/env.sh > "$out/env.sh"
source "$out/env.sh"
F="$R/fix"
checkpins(){
  (cd "$APP/Contents"; grep -E '^[0-9a-f]{64}  ' "$BASE/reports/q23/lead/mac3.ready" | shasum -a 256 -c -)
  shasum -a 256 -c reports/q23/lead/sdk5.ready
  pin
  if [[ -f "$R/binaries.sha256" ]]; then shasum -a 256 -c "$R/binaries.sha256"; else pin > "$R/binaries.sha256"; fi
}
checkpins
shasum -a 256 reports/q23/lead/{mac3.ready,sdk5.ready,mac3-before.json,mac3-after.json} tests/q23-chat/* tests/{cli_desktop_controls,cli_desktop_inbox,cli_desktop_plans,cli_desktop_attachments,cli_desktop_delivery,desktop_fixture_sqlite}.py tests/q22-chat/private.py reports/q22/3/C05/live.py reports/q23/chat/mac2/reverse2/{Reverse.swift,reverse.py} dunlin-copilot/macos/Sources/DunlinApp/Agent/PermissionModePicker.swift >"$R/inputs.sha256"
python3 -B - <<'PY'
from pathlib import Path
import hashlib,json
before,after=[json.loads(Path("reports/q23/lead/mac3-"+i+".json").read_text()) for i in ("before","after")]
changed=sorted(k for k in before.keys()|after.keys() if before.get(k)!=after.get(k))
print("manifest delta",changed)
assert set(changed)<= {"tests/q23-timeout/progress_audit.py"}
for k,h in before.items():
    if k.startswith("tests/q23-chat/") or k.endswith("/PermissionModePicker.swift"):
        print("INPUT",k,h)
        assert hashlib.sha256(Path(k).read_bytes()).hexdigest()==h==after[k]
PY
suite(){
  local script="$D/$1.sh"
  shift
  echo RUN "$script" "$@"
  sed '/^source tests\/q23-chat\/env.sh$/d' "$script" > "$out/${script##*/}"
  (source "$out/${script##*/}" "$@")
  echo PASS "$script"
  checkpins
}
# 两个反向场景分别验证默认模式和在线开启。保留原有脚本中的全部断言。
reverse_case(){
  local name="$1" src="$2"
  echo RUN "$name"
  shasum -a 256 "$src"/{Reverse.swift,reverse.py}
  sed -n '/^compiler=/,/^set +x/p' "$D/reverse.sh" | sed 's@"$D/Reverse@"$src/Reverse@g;s@"$D/reverse.py@"$src/reverse.py@g;s@"$W/reverse"@"$W/$name"@g' >"$R/$name.sh"
  (export PYTHONPATH="$D"; source "$R/$name.sh"; echo exit=0) >"$R/$name.log" 2>&1
  checkpins
}
case ${2:-all} in
  all)
    suite restore mac3
    reverse_case online "$D"
    suite compile mac3
    suite host mac3 plans manual pending live mode restore files queue image only multi freeze cli_image cli_only cli_multi
    reverse_case ordinary "$BASE/reports/q23/chat/mac2/reverse2"
    suite cli mac3
    ;;
  cli) suite cli mac3 ;;
  online) reverse_case online "$D" ;;
  ordinary) reverse_case ordinary "$BASE/reports/q23/chat/mac2/reverse2" ;;
  *) exit 64 ;;
esac
shasum -a 256 -c "$R/inputs.sha256"
date -u
echo exit=0
