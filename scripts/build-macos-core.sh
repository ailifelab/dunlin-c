#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
sh scripts/check-macos-deprecated-apis.sh
export MACOSX_DEPLOYMENT_TARGET=26.0
native_deps="$(sh scripts/build-macos-native-deps.sh)"
media_deps="$(sh scripts/build-macos-media.sh "$native_deps")"
pcre2_deps="$(sh scripts/build-macos-pcre2.sh "$native_deps")"
if [ -e build/native-deps/media-current ] && [ ! -L build/native-deps/media-current ]; then
  printf '%s\n' 'Refusing to replace an unmanaged media dependency directory' >&2; exit 2
fi
ln -sfn "$(basename "$media_deps")" build/native-deps/media-current
core_build="${DUNLIN_CORE_BUILD_DIR:-build/desktop/native-26-source}"
case "$core_build" in build/desktop/*) ;; *) printf '%s\n' 'Core build output must stay under build/desktop' >&2; exit 2;; esac
make BUILD="$core_build" JSON_C_PREFIX="$native_deps" CFLAGS='-O2 -g -std=c11 -Wall -Wextra -Wpedantic -Werror=deprecated-declarations -mmacosx-version-min=26.0' "$core_build/libdunlin.a" "$core_build/libdunlin-kernel.a"
mkdir -p "$core_build/objects-v51"
python3 -B scripts/compile-macos-languages.py "$core_build/objects-v51/dunlin_languages.inc"
xml_include="$(xcrun --show-sdk-path)/usr/include/libxml2"
compile_desktop_source() {
  cc -O2 -g -std=c11 -mmacosx-version-min=26.0 -D_DARWIN_C_SOURCE -DDUNLIN_WITH_DSH \
    -Wall -Wextra -Werror=deprecated-declarations -Iinclude -Ivendor/libyaml/include \
    -include modules/config_yaml/build_config.h -I"$native_deps/include" \
    -I"$media_deps/include" -I"$xml_include" -I"$core_build/objects-v51" "$@"
}
set --
for source in dunlin-compact/platform/macos/worker_guest_bundle.c dunlin-compact/platform/macos/worker_guest_helper.c desktop/*.c modules/*/*.c compat/dsh/*.c vendor/libyaml/src/*.c; do
  # These translation units contain only Linux implementations. On macOS they
  # produce empty objects and libtool warns when adding them to the archive.
  case "$source" in
    compat/dsh/linux_runtime.c) continue ;;
    # 调度器由 libdunlin.a 提供，终端显示由命令入口直接链接，桌面库不重复归档。
    modules/tool_batch/scheduler.c|modules/terminal_display/display.c) continue ;;
  esac
  object="$core_build/objects-v51/$(printf '%s' "$source" | tr / _)o"
  if [ "$source" = desktop/project_files.c ]; then
    compile_desktop_source -DDUNLIN_WITH_PCRE2 -I"$pcre2_deps/include" -c "$source" -o "$object"
  else
    compile_desktop_source -c "$source" -o "$object"
  fi
  set -- "$@" "$object"
done
xcrun libtool -static -o "$core_build/libdunlin-desktop.next.a" "$@" "$pcre2_deps/lib/libpcre2-8.a"
install -m 644 "$pcre2_deps/LICENSE" "$core_build/PCRE2-LICENSE.next.txt"
mv -f "$core_build/libdunlin-desktop.next.a" "$core_build/libdunlin-desktop.a"
mv -f "$core_build/PCRE2-LICENSE.next.txt" "$core_build/PCRE2-LICENSE.txt"
