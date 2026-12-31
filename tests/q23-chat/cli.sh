#!/bin/bash
source tests/q23-chat/env.sh
tag=${1:?}
result=0
for target in plans private attachments delivery live;do
  log="$R/$tag-$target.log"
  [[ ! -e "$log" ]]
  case "$target" in
    plans) script=tests/q23-chat/plans.py;;
    private) script=tests/q22-chat/private.py;;
    live) script=reports/q22/3/C05/live.py;;
    *) script=tests/cli_desktop_$target.py;;
  esac
  args=("$CLI" "$LIB")
  if [[ $target == private ]];then args=("$LIB" "$CLI");fi
  (
    date -u
    pin
    shasum -a 256 "$script"
    printf 'python3 -Bu %q %q %q\n' "$script" "${args[@]}"
    set +e
    python3 -Bu "$script" "${args[@]}"
    rc=$?
    echo "exit=$rc"
    pin
  ) >"$log" 2>&1
  echo "$target"; grep -E '^PASS|^exit=|Error:|^FAIL' "$log"|cut -c1-240
  grep -qx "exit=0" "$log" || result=1
done
exit "$result"
