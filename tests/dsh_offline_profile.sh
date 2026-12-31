#!/bin/sh
# Run inside a disposable copy of the host, with its own private HOME.
set -eu
umask 077
node=$1
digest=$2
run() {
  env -i HOME="$HOME" PATH=/usr/bin:/bin TMPDIR="$TMPDIR" LD_LIBRARY_PATH="$PWD/lib" \
    "$node" dsh_offline_profile.mjs "$1" "$2" "$digest"
}
run create install
env -i HOME="$HOME" PATH=/usr/bin:/bin TMPDIR="$TMPDIR" LD_LIBRARY_PATH="$PWD/lib" \
  "$node" dsh_offline_refusals.mjs "$digest"
for action in interrupt disable enable active disable remove removed; do
  run execute "$action"
  run manage "$action"
done
