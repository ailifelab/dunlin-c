#!/bin/sh
# Xcode invokes only the C/services build and bundle resources, never SwiftPM,
# launching engines, distribution signing, uploading, or accessing user/model state.
set -eu
cd "$(dirname "$0")/.."
sh scripts/check-macos-deprecated-apis.sh
# Finder-launched Xcode does not inherit a login shell's Homebrew PATH.
# Resolve build tools without sourcing shell profiles or changing the system.
PATH="${PATH:-/usr/bin:/bin:/usr/sbin:/sbin}:/opt/homebrew/bin:/usr/local/bin"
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
    sh scripts/build-macos-workspace-runner.sh "$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/dunlin-workspace-runner"
    sh scripts/build-macos-workspace-guest-host.sh "$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/dunlin-workspace-guest-job"
    DUNLIN_CORE_BUILD_DIR="$core_build" sh scripts/build-macos-docker-broker.sh "$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/dunlin-docker-broker"
    DUNLIN_CORE_BUILD_DIR="$core_build" sh scripts/build-macos-ssh-broker.sh "$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers/dunlin-ssh-broker"
    sh scripts/macos-workspace-helper-seal.sh "$TARGET_BUILD_DIR/$WRAPPER_NAME"
    sh scripts/stage-macos-worker-guest.sh "$TARGET_BUILD_DIR/$WRAPPER_NAME"
    install -m 755 "$core_build/dunlin" "$TARGET_BUILD_DIR/$EXECUTABLE_FOLDER_PATH/dunlin"
    command_identity=-
    if [ "${CODE_SIGNING_ALLOWED:-NO}" = YES ] && [ -n "${EXPANDED_CODE_SIGN_IDENTITY:-}" ]; then
      command_identity=$EXPANDED_CODE_SIGN_IDENTITY
    fi
    sh scripts/stage-macos-project-command.sh "$TARGET_BUILD_DIR" \
      "$TARGET_BUILD_DIR/$CONTENTS_FOLDER_PATH/Helpers" "$command_identity"
    /usr/bin/codesign --force --options runtime --timestamp=none --sign "$command_identity" --identifier org.dunlin.desktop.command \
      "$TARGET_BUILD_DIR/$EXECUTABLE_FOLDER_PATH/dunlin"
    resources="$TARGET_BUILD_DIR/$UNLOCALIZED_RESOURCES_FOLDER_PATH"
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
    ;;
  *) exit 2;;
esac
