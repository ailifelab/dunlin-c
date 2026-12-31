set -euC
[ "$(uname -s)" = Darwin ]
p=tests/q23-sysui
d=reports/q23/sysui
t=$(mktemp -d /private/tmp/i04.XXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME="$t" CFFIXED_USER_HOME="$t" TMPDIR="$t"
mkdir "$d/$1"
{ cat "$d/mac2-run/inputs.sha256"; shasum -a 256 "$p/Boundary.swift" "$p/boundary.sh"; } > "$d/$1/inputs.sha256"
# 仅换入边界案例，沿用原宿主与系统导入检查。
cp "$p/Editor.swift" "$p/editor.py" "$t/"
cp "$p/Boundary.swift" "$t/Cancel.swift"
sed "s@fix-inputs.sha256@$1/inputs.sha256@g;s@\$p/editor.py@$t/editor.py@g" "$p/fix.sh" > "$t/run.sh"
bash "$t/run.sh" "$1/Boundary" Cancel
