#!/bin/sh
set -eu
build=${1:?supply a Linux SDK/dependency build};shift
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname "$(dirname "$(dirname "$here")")")
out=$(mktemp -d)
trap 'rm -rf -- "$out"' EXIT
cc -D_GNU_SOURCE -std=c11 -O1 -g ${ACCOUNT_TEST_CFLAGS:-} -Wall -Wextra -Wno-unused-function -I"$root/include" -I"$root/dunlin-copilot/linux" -I"$build/deps/include" $(pkg-config --cflags gtk+-3.0 libsecret-1) "$here/account_login.c" "$root/dunlin-copilot/linux/native_vault.c" "$root/dunlin-copilot/linux/ui.c" "$root/dunlin-copilot/linux/appearance.c" -L"$build/lib" -l:libdunlin-desktop.so.1 -Wl,-rpath,"$build/lib" $(pkg-config --libs gtk+-3.0 libsecret-1) -o "$out/account-login"
if [ "${1:-}" = "--matrix" ]; then
 for provider in deepseek kimi; do
  for scenario in success authorization-failure failure chooser-cancel cancel close retry fallback; do "$out/account-login" "$provider" "$scenario"; done
 done
 "$out/account-login" kimi poll-retry
 "$out/account-login" kimi poll-denied
 "$out/account-login" kimi poll-storage
elif [ "${1:-}" = "--real" ]; then
 DUNLIN_ACCOUNT_TEST_REAL_VAULT=1 "$out/account-login" deepseek success
 DUNLIN_ACCOUNT_TEST_REAL_VAULT=1 "$out/account-login" kimi success
else
 "$out/account-login" "$@"
fi
