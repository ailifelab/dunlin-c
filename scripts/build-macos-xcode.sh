#!/bin/sh
# 只组装当前 Xcode 目标。发行组件在外层签名前就绪，不另做导出或启动应用。
set -eu
cd "$(dirname "$0")/.."
sh scripts/check-macos-deprecated-apis.sh
# Finder-launched Xcode does not inherit a login shell's Homebrew PATH.
# Resolve build tools without sourcing shell profiles or changing the system.
PATH="${PATH:-/usr/bin:/bin:/usr/sbin:/sbin}:/opt/homebrew/bin:/usr/local/bin"
# 图形界面启动的 Xcode 可以使用工作区内独立安装的构建工具，不读取用户 shell 配置。
if ! command -v cmake >/dev/null 2>&1; then
  for cmake_dir in "$PWD/build/tools/cmake-4.4.4/bin" "$PWD/build/tools/cmake/data/bin" "$PWD/build/tools/bin"; do
    if [ -x "$cmake_dir/cmake" ]; then
      PATH="$PATH:$cmake_dir"
      break
    fi
  done
fi
export PATH
case "${CONFIGURATION:-}" in Debug|Release) ;; *) exit 2;; esac
core_build="${DUNLIN_CORE_BUILD_DIR:-build/desktop/xcode-$CONFIGURATION}"
case "${1:-}" in
  core)
    export DUNLIN_CORE_BUILD_DIR="$core_build"
    sh scripts/build-macos-core.sh
    native_deps=build/native-deps/macos26
    media_deps=build/native-deps/media-current
    make BUILD="$DUNLIN_CORE_BUILD_DIR" JSON_C_PREFIX="$native_deps" \
      DESKTOP_SDK="$DUNLIN_CORE_BUILD_DIR" DESKTOP_SDK_LIBRARY=libdunlin-desktop.a \
      CFLAGS='-O2 -g -std=c11 -Wall -Wextra -Wpedantic -Werror=deprecated-declarations -mmacosx-version-min=26.0' \
      DESKTOP_LIBS="$native_deps/lib/libjson-c.a $media_deps/lib/libcurl.a $native_deps/lib/libssl.a $native_deps/lib/libcrypto.a -framework SystemConfiguration -framework Security -framework CoreFoundation -framework CoreServices -framework ImageIO -framework CoreGraphics -lsqlite3 -lxml2 -liconv -lz -lm" \
      "$DUNLIN_CORE_BUILD_DIR/dunlin"
    ;;
  resources)
    for tool in node npm; do
      if ! command -v "$tool" >/dev/null 2>&1; then
        printf '%s\n' "Dunlin resource build requires $tool. Install Node.js with npm, then reopen Xcode (searched PATH: $PATH)." >&2
        exit 2
      fi
    done
    test -n "${TARGET_BUILD_DIR:-}"
    test -n "${UNLOCALIZED_RESOURCES_FOLDER_PATH:-}"
    test -n "${EXECUTABLE_FOLDER_PATH:-}"
    test -n "${CONTENTS_FOLDER_PATH:-}"
    test -n "${WRAPPER_NAME:-}"
    command_identity=-
    if [ "${CODE_SIGNING_ALLOWED:-NO}" = YES ] && [ -n "${EXPANDED_CODE_SIGN_IDENTITY:-}" ]; then
      command_identity=$EXPANDED_CODE_SIGN_IDENTITY
    fi
    release_sign=0
    if [ "$CONFIGURATION" = Release ] && [ "${CODE_SIGNING_ALLOWED:-NO}" = YES ]; then
      case "${CODE_SIGN_IDENTITY:-} ${EXPANDED_CODE_SIGN_IDENTITY_NAME:-}" in
        *"Developer ID Application"*) release_sign=1 ;;
      esac
    fi
    # 先核对签名类型和授权。缺少命令授权时不要先替换原有助手。
    if [ "$CONFIGURATION" = Debug ] && [ "$command_identity" != - ]; then
      # 受保护钥匙串必须由自带有效开发描述文件的独立命令宿主访问。
      python3 -B scripts/stage-macos-debug-command.py "$core_build/dunlin" "$TARGET_BUILD_DIR/$WRAPPER_NAME"
    elif [ "$release_sign" = 1 ]; then
      # 发行版等所有嵌套代码就绪后统一签名。此处不覆盖上次构建的启动器。
      python3 -B scripts/stage-macos-release.py check "$core_build/dunlin" "$TARGET_BUILD_DIR/$WRAPPER_NAME"
    else
      nested="$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/Dunlin Command.app"
      if [ -e "$nested" ] || [ -L "$nested" ]; then
        printf '构建目录已包含独立签名的 Command，不能覆盖为平面命令。冲突路径为 %s\n' "$nested" >&2
        exit 2
      fi
      install -m 755 "$core_build/dunlin" "$TARGET_BUILD_DIR/$EXECUTABLE_FOLDER_PATH/dunlin"
      /usr/bin/codesign --force --options runtime --timestamp=none --sign "$command_identity" --identifier org.dunlin.desktop.command \
        "$TARGET_BUILD_DIR/$EXECUTABLE_FOLDER_PATH/dunlin"
    fi
    # 增量构建时清除已退役的嵌套组件及摘要，不能重新签入新包。
    for retired in dunlin-workspace-runner dunlin-workspace-guest-job; do
      rm -f "$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/$retired" \
        "$TARGET_BUILD_DIR/$UNLOCALIZED_RESOURCES_FOLDER_PATH/$retired.sha256"
    done
    DUNLIN_CORE_BUILD_DIR="$core_build" sh scripts/build-macos-docker-broker.sh "$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/dunlin-docker-broker"
    DUNLIN_CORE_BUILD_DIR="$core_build" sh scripts/build-macos-ssh-broker.sh "$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/dunlin-ssh-broker"
    sh scripts/stage-macos-worker-guest.sh "$TARGET_BUILD_DIR/$WRAPPER_NAME"
    sh scripts/stage-macos-project-command.sh "$TARGET_BUILD_DIR" \
      "$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers" "$command_identity"
    resources="$TARGET_BUILD_DIR/$UNLOCALIZED_RESOURCES_FOLDER_PATH"
    python3 -B scripts/compile-macos-languages.py --resources "$resources"
    mkdir -p "$resources/ThirdParty"
    mkdir -p "$resources/ContextStrategies/extractive"
    cp compat/context/extractive/dunlin.json compat/context/extractive/strategy.py "$resources/ContextStrategies/extractive/"
    cp vendor/libyaml/License "$resources/ThirdParty/libyaml-MIT.txt"
    cp build/native-deps/macos26/licenses/json-c.txt "$resources/ThirdParty/json-c-MIT.txt"
    cp build/native-deps/macos26/licenses/openssl.txt "$resources/ThirdParty/OpenSSL-Apache-2.0.txt"
    cp build/native-deps/media-current/COPYING "$resources/ThirdParty/curl.txt"
    cp "$core_build/PCRE2-LICENSE.txt" "$resources/ThirdParty/PCRE2-LICENSE.txt"
    # Optional compatibility assets are build inputs, not an installed engine.
    sh scripts/stage-macos-dsh-assets.sh "$core_build" "$TARGET_BUILD_DIR" "$resources"
    if [ "$release_sign" = 1 ]; then
      python3 -B scripts/stage-macos-release.py sign "$core_build/dunlin" "$TARGET_BUILD_DIR/$WRAPPER_NAME"
    fi
    ;;
  *) exit 2;;
esac
