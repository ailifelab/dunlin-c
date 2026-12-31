set -euC
[ "$(uname -s)" = Darwin ]
d=reports/q23/sysui
p=tests/q23-sysui
tag="recheck-$(date -u +%Y%m%dT%H%M%SZ)-$$"
t=$(mktemp -d /private/tmp/i04.XXXXXX)
trap 'rm -rf "$t"' EXIT
export HOME="$t" CFFIXED_USER_HOME="$t" TMPDIR="$t"
# 仅更新新包的哈希，源文件或测试变化时停止并重新核对。
lib=$(head -1 "$d/fix-inputs.sha256" | cut -c67-)
{ shasum -a 256 "$lib"; tail -n +2 "$d/fix-inputs.sha256"; } > "$d/$tag.sha256"
sed "s/fix-inputs.sha256/$tag.sha256/g" "$p/fix.sh" > "$t/run.sh"
echo "$d/$tag"
for mode in Editor Cancel Race; do
  bash "$t/run.sh" "$tag-$mode" "$mode"
  grep '^PASS' "$d/$tag-$mode.log"
done
