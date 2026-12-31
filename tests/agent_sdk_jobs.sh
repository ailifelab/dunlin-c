#!/bin/sh
# From the repository root, pass a new disposable directory. Stop at the
# first Make invocation, before any compilation or toolchain activity.
set -eu
umask 077
root=$1
mkdir "$root"
mkdir "$root/bin" "$root/lib" "$root/curl"
touch "$root/lib/libjson-c.a" "$root/sqlite3.c" "$root/curl/curl.h"
cat >"$root/bin/make" <<'SH'
#!/bin/sh
printf 'MAKEFLAGS=%s\n' "$MAKEFLAGS"
test "$MAKEFLAGS" = -j1 || exit 1
printf 'CFLAGS=%s\n' "$CFLAGS"
test "$CFLAGS" = '-O1 -g -g0' || exit 1
if [ "$(uname -s)" = Darwin ]; then
    test "${ZERO_AR_DATE:-}" = 1 || exit 1
fi
for arg do
    case "$arg" in
        -j*|--jobs*|MAKEFLAGS=*) echo "Unexpected concurrency override: $arg" >&2; exit 1 ;;
    esac
done
exit 37
SH
chmod 700 "$root/bin/make"
status=0
PATH="$root/bin:$PATH" MAKEFLAGS=-j1 CFLAGS='-O1 -g' sh scripts/stage-agent-sdk.sh \
    "$root/work" "$root/out" "$root" "$root" "$root" || status=$?
test "$status" = 37
echo 'PASS staging respects host Make parallelism'
echo 'PASS staging retains host optimization and suppresses build-directory debug info'
