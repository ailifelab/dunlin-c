#!/bin/bash
set -euo pipefail
umask 077
tag=${1:?}
[[ "$tag" =~ ^[a-z0-9_-]+$ ]]
out="$PWD/reports/q23/chat/mac2/$tag"
mkdir "$out"
mkdir "$out/fix"
exec > "$out/run.log" 2>&1
date -u
# 复用原脚本，只替换库、日志和隔离目录。短路径避免本地 IPC 名称超限。
export OUT="$out"
sed -e 's@build/q22-h@build/q23-c@' -e 's@W="$R/.work"@W="$R/.mac2"; R="$OUT"@' tests/q23-chat/env.sh > "$out/env.sh"
source "$out/env.sh"
F="$R/fix"
checkpins(){
  (cd "$APP/Contents"; grep -E '^[0-9a-f]{64}  ' "$BASE/reports/q23/lead/mac2.ready" | shasum -a 256 -c -)
  shasum -a 256 -c reports/q23/lead/sdk3.ready
  pin
}
checkpins
shasum -a 256 reports/q23/lead/{mac2.ready,sdk3.ready,mac2-before.json,mac2-after.json} "$D"/* >"$R/inputs.sha256"
python3 -B - <<'PY'
from pathlib import Path
import hashlib,json
before,after=[json.loads(Path("reports/q23/lead/mac2-"+i+".json").read_text()) for i in ("before","after")]
changed=sorted(k for k in before.keys()|after.keys() if before.get(k)!=after.get(k))
print("manifest delta",changed)
assert set(changed)<= {"tests/q23-timeout/compat.py"}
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
case ${2:-all} in
  all)
    suite compile mac2
    suite host mac2 files queue plans restore manual pending image only multi freeze live mode cli_image cli_only cli_multi
    suite restore mac2
    suite cli mac2
    ;;
  cli) suite cli mac2 ;;
  *) exit 64 ;;
esac
shasum -a 256 -c "$R/inputs.sha256"
date -u
echo exit=0
