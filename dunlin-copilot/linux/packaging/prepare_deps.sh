#!/bin/sh
# Run the pinned upstream build systems after verifying every input.
set -eu
root=$(cd ../.. && pwd -P)
tool=$1
prefix=$2
cache=$3
jobs=$4
offline=${5:-}

case "${jobs#-}" in
    ''|*[!0-9]*) echo 'Invalid dependency build job count' >&2; exit 2 ;;
esac
if [ "$jobs" -lt 1 ]; then jobs=1; fi
mkdir -p -- "$(dirname -- "$prefix")" "$cache"
prefix=$(realpath -m -- "$prefix")
cache=$(realpath -- "$cache")
# Serialize updates to this prefix across independent Make invocations.
exec 9>"$prefix.lock"
flock 9
work=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-linux-deps-XXXXXXXX")
download=
cleanup() {
    rm -rf -- "$work"
    if [ -n "$download" ]; then rm -f -- "$download"; fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

"$tool" plan packaging/sqlite-pin.json "$root/vendor/native-macos/pins.json" \
    "$root/vendor/media-curl/pin.json" > "$work/plan"
tab=$(printf '\t')
while IFS="$tab" read -r name version url algorithm checksum; do
    filename=${url##*/}
    cached="$cache/$filename"
    if [ ! -e "$cached" ]; then
        if [ -n "$offline" ]; then
            printf 'Offline dependency missing: %s\n' "$cached" >&2
            exit 1
        fi
        download=$(mktemp "$cache/.dunlin-download-XXXXXXXX")
        curl --disable --fail --silent --show-error --location \
            --connect-timeout 90 --speed-limit 1 --speed-time 90 \
            --proto '=https' --proto-redir '=https' --output "$download" "$url"
        "$tool" verify "$algorithm" "$checksum" "$download"
        mv -fT -- "$download" "$cached"
        download=
    fi
    # The unpacker reads the same private bytes that were verified.
    archive="$work/$filename"
    cp -- "$cached" "$archive"
    "$tool" verify "$algorithm" "$checksum" "$archive"
    case "$name" in
        sqlite) sqlite_archive=$archive ;;
        json-c) json_archive=$archive; json_version=$version ;;
        curl) curl_archive=$archive; curl_version=$version ;;
        openssl) ssl_archive=$archive; ssl_version=$version ;;
    esac
done < "$work/plan"

unzip -q "$sqlite_archive" -d "$work"
json_source="$work/json-c-$json_version"
curl_source="$work/curl-$curl_version"
ssl_source="$work/openssl-$ssl_version"
for archive in "$json_archive" "$curl_archive" "$ssl_archive"; do
    tar --no-same-owner -xf "$archive" -C "$work"
done
"$tool" patch "$root/vendor/native-macos/json-c-release-free.json" "$json_source/json_object.c"

inc="$prefix/include"
lib="$prefix/lib"
notices="$prefix/licenses"
mkdir -p -- "$inc" "$lib" "$notices" "$work/json-build"
# Once output mutation starts, a failed build must force the next Make to retry.
rm -f -- "$prefix/ready"
sqlite_source="$work/${sqlite_archive##*/}"
sqlite_source=${sqlite_source%.zip}
cp -- "$sqlite_source/sqlite3.h" "$sqlite_source/sqlite3ext.h" "$inc/"
awk 'BEGIN { RS = "\n" } {
    end = index($0, "*/")
    if (end) { print substr($0, 1, end + 1); exit }
    print
}' "$sqlite_source/sqlite3.c" > "$notices/SQLite.txt"
printf '%s\n' 'https://sqlite.org/copyright.html' >> "$notices/SQLite.txt"
"${CC:-cc}" -O2 -fPIC "-I$inc" -DSQLITE_ENABLE_FTS5 -DSQLITE_THREADSAFE=1 \
    -DSQLITE_OMIT_LOAD_EXTENSION -c "$sqlite_source/sqlite3.c" -o "$work/sqlite3.o"
"${AR:-ar}" rcs "$lib/libsqlite3.a" "$work/sqlite3.o"

cp -- "$json_source/COPYING" "$notices/json-c.txt"
cp -- "$curl_source/COPYING" "$notices/curl.txt"
cp -- "$ssl_source/LICENSE.txt" "$notices/OpenSSL.txt"
(
    cd "$work/json-build"
    # Optional libbsd would add an install dependency on older glibc hosts.
    cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF \
        -DENABLE_THREADING=ON -DDISABLE_EXTRA_LIBS=ON -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
        "-DCMAKE_INSTALL_PREFIX=$prefix" -DCMAKE_INSTALL_LIBDIR=lib "$json_source"
    make -j "$jobs" install
)
(
    cd "$ssl_source"
    perl ./Configure no-shared no-module no-tests -fPIC \
        "--prefix=$prefix" --libdir=lib --openssldir=/etc/ssl
    make -j "$jobs" build_libs
    make -j1 install_dev
)
(
    cd "$curl_source"
    ./configure "--prefix=$prefix" "--libdir=$lib" "--with-openssl=$prefix" \
        --with-ca-path=/etc/ssl/certs --with-ca-bundle=/etc/ssl/certs/ca-certificates.crt \
        --disable-shared --enable-static --with-pic --enable-websockets \
        --without-libpsl --without-libidn2 --without-brotli --without-zstd \
        --without-nghttp2 --without-libssh2 --disable-ldap --disable-ldaps \
        --disable-manual --disable-docs --disable-ftp --disable-file \
        --disable-dict --disable-gopher --disable-imap --disable-mqtt \
        --disable-pop3 --disable-rtsp --disable-smb --disable-smtp \
        --disable-telnet --disable-tftp
    make -C lib -j "$jobs" install
    make -C include -j1 install
)
touch "$prefix/ready"
