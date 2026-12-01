#!/bin/sh
set -eu
test -f /.dockerenv
test "$(id -u)" = 0
test ! -e /var/lib/dunlin-admin-install
test ! -e /usr/share/dunlin-p2-fixture
if dpkg-query -W dunlin-copilot >/dev/null 2>&1; then
    echo 'Refusing to test on a system with Dunlin installed' >&2
    exit 2
fi
candidate=$1
expected=$2
. /etc/os-release
case $VERSION_ID in
    18.04) other_series=24.04 ;;
    24.04) other_series=18.04 ;;
    *) exit 2 ;;
esac
series=$VERSION_ID
arch=$(dpkg --print-architecture)
work=$(mktemp -d)
trap 'find "$work" -depth -delete' EXIT
chmod 0755 "$work"
installer=${3:-/usr/sbin/dunlin-admin-install}
verify() {
    "$installer" "$1" --ubuntu "$2" --approve-sha256 "$3"
}
apply() {
    "$installer" "$1" --ubuntu "$series" --approve-sha256 "$2" --apply
}
make_package() {
    version=$1
    folder="$work/$version"
    mkdir -p "$folder/DEBIAN" "$folder/usr/share/dunlin-p2-fixture"
    printf '%s\n' 'Package: dunlin-copilot' "Version: $version" "Architecture: ${4:-$arch}" \
        'Maintainer: Test <test@example.invalid>' 'Description: Disposable administrator boundary fixture' > "$folder/DEBIAN/control"
    if [ -n "${3:-}" ]; then
        printf 'X-Dunlin-Ubuntu-Series: %s\n' "$3" >> "$folder/DEBIAN/control"
    fi
    printf '%s\n' "$version" > "$folder/usr/share/dunlin-p2-fixture/effect"
    if [ "${2:-}" = fail ]; then
        printf '%s\n' '#!/bin/sh' 'exit 21' > "$folder/DEBIAN/postinst"
        chmod 0755 "$folder/DEBIAN/postinst"
    fi
    dpkg-deb --build "$folder" "$folder.deb" >/dev/null
}
sha() { sha256sum "$1" | cut -d ' ' -f 1; }
reject() {
    if "$@" > "$work/refusal.out" 2> "$work/refusal.err"; then
        echo 'Expected refusal' >&2
        exit 1
    fi
}
verify "$candidate" "$series" "$expected" | grep -F '"status": "verified-only"'
reject verify "$candidate" "$other_series" "$expected"
grep -F 'host release differs' "$work/refusal.err"
reject verify "$candidate" "$series" "$(printf '%064d' 0)"
grep -F 'do not match' "$work/refusal.err"
make_package 1.0+fixture no-failure "$other_series"
foreign="$work/1.0+fixture.deb"
reject verify "$foreign" "$series" "$(sha "$foreign")"
grep -F 'package metadata declares a different Ubuntu target' "$work/refusal.err"
case $arch in
    arm64) other_arch=amd64 ;;
    amd64) other_arch=arm64 ;;
    *) exit 2 ;;
esac
make_package 1.2+fixture no-failure "$series" "$other_arch"
foreign="$work/1.2+fixture.deb"
reject verify "$foreign" "$series" "$(sha "$foreign")"
grep -F 'package or architecture' "$work/refusal.err"
ln -s "$candidate" "$work/link.deb"
reject verify "$work/link.deb" "$series" "$expected"
mkfifo "$work/fifo.deb"
reject timeout 3 "$installer" "$work/fifo.deb" --ubuntu "$series" --approve-sha256 "$expected"
grep -F 'bounded regular package' "$work/refusal.err"
reject runuser -u nobody -- "$installer" "$candidate" --ubuntu "$series" --approve-sha256 "$expected" --apply
grep -F 'requires an administrator' "$work/refusal.err"
test ! -e /var/lib/dunlin-admin-install
make_package 9.0+fixture
first="$work/9.0+fixture.deb"
mkdir -m 0700 /var/lib/dunlin-admin-install
(
    flock -x 9
    reject apply "$first" "$(sha "$first")"
    grep -F 'another administrator install is active' "$work/refusal.err"
) 9>/var/lib/dunlin-admin-install/.lock
test ! -e /usr/share/dunlin-p2-fixture/effect
legacy=$(printf '%064d' 0)
legacy_receipt="/var/lib/dunlin-admin-install/$legacy.json"
printf '{"architecture": "%s", "installer_exit": 0, "package": "dunlin-copilot", "previous_version": null, "sha256": "%s", "status": "installed", "ubuntu": "%s", "version": "1.0+fixture"}\n' \
    "$arch" "$legacy" "$series" > "$legacy_receipt"
cp "$legacy_receipt" "$work/legacy.json"
apply "$first" "$(sha "$first")" | grep -F '"status": "installed"'
cmp "$work/legacy.json" "$legacy_receipt"
test "$(cat /usr/share/dunlin-p2-fixture/effect)" = 9.0+fixture
reject apply "$first" "$(sha "$first")"
grep -F 'instead of replaying' "$work/refusal.err"
make_package 8.0+fixture
old="$work/8.0+fixture.deb"
reject apply "$old" "$(sha "$old")"
grep -F 'downgrade' "$work/refusal.err"
test "$(cat /usr/share/dunlin-p2-fixture/effect)" = 9.0+fixture
make_package 9.1+fixture fail
failed="$work/9.1+fixture.deb"
reject apply "$failed" "$(sha "$failed")"
grep -F '"status": "unknown"' "/var/lib/dunlin-admin-install/$(sha "$failed").json"
test "$(cat /usr/share/dunlin-p2-fixture/effect)" = 9.1+fixture
make_package 9.2+fixture
later="$work/9.2+fixture.deb"
reject apply "$later" "$(sha "$later")"
grep -F 'pending or unknown' "$work/refusal.err"
test "$(cat /usr/share/dunlin-p2-fixture/effect)" = 9.1+fixture
echo 'PASS exact candidate verification; real isolated dpkg effect, explicit administrator, no replay/downgrade, unknown-effect barrier.'
