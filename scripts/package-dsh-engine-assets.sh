#!/bin/sh
set -eu
source_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname "$source_dir")
scratch=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-engine-archive.XXXXXXXX")
trap 'rm -f -- "$scratch/packer"; rmdir -- "$scratch"' EXIT
trap 'exit 1' HUP INT TERM
if [ "$(uname -s)" = Darwin ]; then
    json_prefix=${JSON_C_PREFIX:-$(sh "$source_dir/macos-json-prefix.sh")}
    crypto_prefix=${OPENSSL_PREFIX:-/opt/homebrew/opt/openssl@3}
    "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -D_DARWIN_C_SOURCE "-I$root/include" \
        "-I$crypto_prefix/include" "-I$json_prefix/include" \
        "$source_dir/package-dsh-engine-assets.c" "$root/dunlin-compact/runtime/json.c" \
        "$json_prefix/lib/libjson-c.a" "$crypto_prefix/lib/libcrypto.a" -o "$scratch/packer"
else
    if [ -n "${JSON_C_PREFIX:-}" ]; then
        json_flags="-I$JSON_C_PREFIX/include"
        json_lib="$JSON_C_PREFIX/lib/libjson-c.a"
    else
        json_flags=$(pkg-config --cflags 'json-c >= 0.15')
        json_lib=$(pkg-config --libs 'json-c >= 0.15')
    fi
    crypto_flags=$(pkg-config --cflags libcrypto)
    crypto_lib=$(pkg-config --libs libcrypto)
    "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror "-I$root/include" $json_flags $crypto_flags \
        "$source_dir/package-dsh-engine-assets.c" "$root/dunlin-compact/runtime/json.c" \
        $json_lib $crypto_lib -o "$scratch/packer"
fi
"$scratch/packer" "$@"
