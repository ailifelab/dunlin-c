set -eu
dest=$1
cli=$2
lib=$PWD/build/q23-a/libdunlin-test.dylib
s=tests/q23-turns
py=/opt/homebrew/bin/python3.12
d=${TMPDIR:?}
test "$d" = "$HOME" && test "$d" = "$CFFIXED_USER_HOME" && test -x "$d/NewHost"
shasum -c reports/q23/lead/sdk1.ready
export FOREIGN_HOST=$d/ForeignNew
shasum -a 256 "$cli" "$lib" "$d/NewHost" "$d/ForeignNew" "$s"/*.sh "$s"/*.swift "$s"/*.py > "$dest/inputs.sha256"
check(){
  name="$1";shift
  rc=0
  "$py" -uB "$@" >"$dest/$name.log" 2>&1 || rc=$?
  echo "$rc" >"$dest/$name.rc"
}
check legacy "$s/legacy.py" "$cli" "$lib" "$d/NewHost" &
check delivery "$s/delivery.py" "$cli" "$lib" "$d/NewHost" cli gui &
check pair "$s/pair.py" "$cli" "$lib" "$d/NewHost" cli gui &
check original tests/cli_desktop_turn_inputs.py "$cli" "$lib"
wait
shasum -c "$dest/inputs.sha256" >"$dest/checked.log"
for item in legacy delivery pair original;do test "$(cat "$dest/$item.rc")" = 0;done
