#!/bin/sh
# Orchestrate the Ubuntu package using the host's Debian tools.
set -eu
export LC_ALL=C

if [ "$#" -ne 1 ]; then
    echo "Usage: deb.sh BUILD" >&2
    exit 2
fi
output=$(cd -- "$1" && pwd -P)
settings=../macos/Configuration/Base.xcconfig
marketing=$(sed -nE 's/^MARKETING_VERSION[[:space:]]*=[[:space:]]*([0-9]+\.[0-9]+\.[0-9]+)[[:space:]]*$/\1/p' "$settings" | head -n 1)
if [ -z "$marketing" ]; then
    echo "Public desktop marketing version is missing" >&2
    exit 1
fi
if [ "${DUNLIN_DEB_BUILD_NUMBER+x}" = x ]; then
    build_number=$DUNLIN_DEB_BUILD_NUMBER
else
    build_number=$(sed -nE 's/^CURRENT_PROJECT_VERSION[[:space:]]*=[[:space:]]*([0-9]+)[[:space:]]*$/\1/p' "$settings" | head -n 1)
fi
case "$build_number" in
    ''|0*|*[!0-9]*)
        echo "Desktop package build number must be a positive decimal integer" >&2
        exit 1
        ;;
esac
version="$marketing~dev.$build_number"

release=/etc/os-release
distribution=
series=
if [ -r "$release" ]; then
    distribution=$(sed -nE 's/^ID="?([^"]*)"?$/\1/p' "$release")
    series=$(sed -nE 's/^VERSION_ID="?([^"]*)"?$/\1/p' "$release")
fi
case "$distribution:$series" in
    ubuntu:18.04|ubuntu:24.04) ;;
    *) echo "Build the Ubuntu package on the matching supported release" >&2; exit 1 ;;
esac
arch=$(dpkg --print-architecture)

# Put the large staging tree on the host's temporary filesystem. Only the
# finished archive is published in the build directory.
stage=$(mktemp -d "${TMPDIR:-/tmp}/dunlin-deb-stage-XXXXXXXX")
archive_tmp=
cleanup() {
    rm -rf -- "$stage"
    if [ -n "$archive_tmp" ]; then rm -f -- "$archive_tmp"; fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
# The outer target finished building all products. This staging invocation
# has no inherited jobserver descriptors, so run install serially.
make -j1 install "BUILD=$output" "DESTDIR=$stage" PREFIX=/usr

mkdir "$stage/debian"
cat > "$stage/debian/control" <<'CONTROL'
Source: dunlin-copilot
Section: utils
Priority: optional
Maintainer: AI Life Lab <ailifelab@users.noreply.github.com>
Standards-Version: 4.1.4

Package: dunlin-copilot
Architecture: any
Description: Dunlin Copilot GTK desktop client
CONTROL
printf '%s\n' 'libdunlin-desktop 1 dunlin-copilot' > "$stage/debian/shlibs.local"
lib=usr/lib/dunlin-copilot
deps=$(
    cd "$stage"
    set -- usr/bin/dunlin-copilot usr/bin/dunlin usr/bin/dunlin-mcp \
        usr/sbin/dunlin-admin-install "$lib/libdunlin-desktop.so.1" usr/libexec/dunlin-scoped-exec
    strip --strip-unneeded "$@" >&2 || exit 1
    dpkg-shlibdeps -O "-l$stage/$lib" -xdunlin-copilot "$@"
)
case "$deps" in
    shlibs:Depends=?*) deps=${deps#shlibs:Depends=} ;;
    *) echo "Unable to determine desktop package dependencies" >&2; exit 1 ;;
esac
rm -r -- "$stage/debian"

meta="$stage/DEBIAN"
mkdir "$meta"
webp=libwebp6
apparmor_dependency=
if [ "$series" = 24.04 ]; then
    webp=libwebp7
    apparmor_dependency=', apparmor (>= 4.0)'
    install -Dm644 packaging/dunlin-copilot.apparmor "$stage/etc/apparmor.d/dunlin-copilot"
    install -m755 packaging/apparmor-postinst "$meta/postinst"
    install -m755 packaging/apparmor-postrm "$meta/postrm"
    printf '%s\n' /etc/apparmor.d/dunlin-copilot > "$meta/conffiles"
fi
cat > "$meta/control" <<CONTROL
Package: dunlin-copilot
Version: $version
Architecture: $arch
X-Dunlin-Ubuntu-Series: $series
Section: utils
Priority: optional
Maintainer: AI Life Lab <ailifelab@users.noreply.github.com>
Depends: $deps, $webp, libwebpdemux2, ca-certificates, tzdata, libatomic1, libstdc++6, bubblewrap (>= 0.2.1), librsvg2-common, adwaita-icon-theme, shared-mime-info, fonts-wqy-microhei$apparmor_dependency
Recommends: gnome-keyring, xdg-desktop-portal, xdg-desktop-portal-gtk
Suggests: python3 (>= 3.8)
Description: Dunlin Copilot GTK desktop client
CONTROL
archive="$output/dunlin-copilot_${version}_${arch}_ubuntu${series}.deb"
archive_tmp=$(mktemp "$output/.dunlin-deb-XXXXXXXX")
dpkg-deb --root-owner-group --build "$stage" "$archive_tmp"
chmod 0644 "$archive_tmp"
mv -fT -- "$archive_tmp" "$archive"
archive_tmp=
printf '%s\n' "$archive"
