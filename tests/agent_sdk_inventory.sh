#!/bin/sh
# Run against a known, isolated SDK with a trusted verifier from the checkout.
set -eu
test "$#" = 3 || test "$#" = 4
runtime=
if test "$#" = 4; then runtime=$(cd "$4" && pwd -P); fi
verify=$(cd "$(dirname "$1")" && pwd -P)/$(basename "$1")
sdk=$(cd "$2" && pwd -P)
mkdir -m 700 "$3"
cd "$3"
cp -R "$sdk" sample
digest=$(sha256sum "$sdk/SHA256SUMS")
digest=${digest%% *}
reject() {
    label=$1
    pin=$2
    expected=$3
    shift 3
    if sh "$verify" sample "$label" "$pin" "$@" >"$label.log" 2>&1; then
        echo "unexpected acceptance: $label" >&2
        exit 1
    fi
    grep -F "$expected" "$label.log"
    test ! -f "$label/c"
    echo "PASS $label"
}
reject wrong-pin 0000000000000000000000000000000000000000000000000000000000000000 'Manifest digest mismatch'
if test -n "$runtime"; then
    cp -R "$runtime" runtime
    r=$(sha256sum runtime/SHA256SUMS)
    reject dsh-pin "$digest" 'Manifest digest mismatch' runtime bad
    echo changed >>runtime/worker.mjs
    reject dsh-modified "$digest" 'Inventory mismatch' runtime "${r%% *}"
fi
echo unexpected >sample/include/extra.h
reject unlisted "$digest" 'Inventory mismatch'
mv sample/include/extra.h extra
ln -s ../INTERNAL sample/include/extra.h
reject linked "$digest" 'Non-regular SDK member'
mv sample/include/extra.h link
echo changed >>sample/examples/host.c
reject changed "$digest" 'Inventory mismatch'
mv sample/lib/libsqlite3.a sqlite.a
reject missing "$digest" 'Missing libsqlite3.a'
# Even a self-consistent fixture must not link two copies of Compact.
mv sqlite.a sample/lib/libsqlite3.a
cp "$sdk/examples/host.c" sample/examples/host.c
cp sample/lib/libdunlin-kernel.a sample/lib/shadow.a
(cd sample && find . -type f ! -path ./SHA256SUMS -print0 |
    LC_ALL=C sort -z | xargs -0 sha256sum >SHA256SUMS)
fixture=$(sha256sum sample/SHA256SUMS)
reject duplicate "${fixture%% *}" 'Duplicate global definitions'
