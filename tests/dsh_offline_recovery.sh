#!/bin/sh
# Run inside an isolated, preverified runtime copy. HOME must be a new private
# direct child of that directory. Does not launch a model or a network service.
set -eu
umask 077
node=$1
pin=$2
run() {
    env -i HOME="$HOME" PATH=/usr/bin:/bin TMPDIR="$TMPDIR" LD_LIBRARY_PATH="$PWD/lib" \
        "$node" dsh_offline_recovery.mjs "$1" "$pin"
}
run seed
run large-lock
run unsafe
status=0
run cut || status=$?
test "$status" = 77
echo 'PASS exited at applying after real pnpm'
run blocked
run broken
run changed-lock
status=0
run half || status=$?
test "$status" = 78
echo 'PASS exited during rollback'
run half-blocked
run recover
run unchanged
run execute
run space
run changed-copy
run unchanged
for fault in ENOSPC EDQUOT killed; do
    if [ "$fault" = killed ]; then
        status=0
        run killed || status=$?
        test "$status" = 137
        test -s "$HOME/commit-reached"
        echo 'PASS killed before publishing verified install'
    else
        run "$fault"
    fi
    run blocked
    run recover
    run unchanged
    run execute
done
run retry
run both
status=0
run commit || status=$?
test "$status" = 79
echo 'PASS exited after commit before cleanup'
run committed
run cleanup-full
run committed-both
run both
run sync-quota
run committed
run first-only
