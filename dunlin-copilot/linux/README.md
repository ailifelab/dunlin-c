# Dunlin Copilot for Ubuntu

The GTK 3 client uses the desktop C API in `include/dunlin/desktop.h`. It shares the macOS client's conversation, project, model, tool, permission, extension and index services. GDK selects X11 or Wayland from the desktop session. Credentials are accessed through the desktop Secret Service, such as an unlocked GNOME Keyring in the login session. Voice and video remain experimental TODOs.

## Chat approvals

The permission menu applies to the selected idle chat and to new chats created in this GTK profile. The choice survives a restart. Each existing chat keeps its own mode. Use General settings to reset the default for future chats to “请求批准”. Command and external tasks do not inherit this GTK preference.

## Build

Build on the Ubuntu release used by the intended machine. Install the release's WebKitGTK and libedit development packages and the native build tools.

```sh
sudo apt-get install build-essential cmake pkg-config perl curl unzip ca-certificates libjson-c-dev libssl-dev zlib1g-dev libgtk-3-dev libsecret-1-dev libxml2-dev libpcre2-dev dpkg-dev
# On Bionic install libwebkit2gtk-4.0-dev; on Noble install libwebkit2gtk-4.1-dev.
```

The dependency bootstrap uses the system json-c and OpenSSL to check the pin manifest and downloads. The first build downloads and verifies the upstream SQLite amalgamation, json-c, OpenSSL and curl sources. The private desktop library links these versions so the application can use FTS5, the SQLite transaction APIs, curl URL validation and current TLS on either distribution. The build uses system GTK and Secret Service. For a build without network access, populate `CACHE` with the exact pinned archives first and set `OFFLINE=1`. Build products are written under `build/linux`; change `BUILD` to an absolute directory to keep outputs for different distributions or architectures separate.

```sh
make -C dunlin-copilot/linux deb
```

Set `DUNLIN_DEB_BUILD_NUMBER` to the release build number to package a
numbered candidate without editing the shared Xcode configuration. The final
DEB is published to `BUILD` after the archive is complete.

When building the optional runtime assets locally, provide Python 3.9+, Node 26 and npm 11 as described below. On stock Ubuntu 18.04, prepare those assets on a modern build host and pass `DSH_ASSETS` to make. To run the development build use `./build/linux/dunlin-copilot`. The Debian package installs the GTK client, private desktop library, application launcher, icon, context strategy, DSH assets and third-party notices. Install the package for the release and architecture with `sudo apt install ./dunlin-copilot_VERSION_ARCH_ubuntuRELEASE.deb`.

## DSH build assets and optional runtime

Prepare the locked Linux assets on a build host with Python 3.9+, Node 26 and npm 11. The script installs packages without lifecycle scripts and selects native packages for Linux/glibc and the requested CPU. This permits building the ARM64 package on a macOS build host. Use `x64` for AMD64.

```sh
python3 scripts/prepare-dsh-assets.py build/linux-assets/arm64 --linux-arch arm64
make -C dunlin-copilot/linux DSH_ASSETS="$PWD/build/linux-assets/arm64" deb
```

To reuse a prepared asset tree with an offline build, set `DSH_ASSETS` for that build as well. The installer checks its file digests and native executable formats before copying files. The default build creates the assets under `build/linux/ExtensionAssets`; the package installs them under `/usr/share/dunlin-copilot/ExtensionAssets`. The optional runtime engine remains disabled until requested by the user. The upstream Node 26.13.0 binaries require glibc 2.28. On Ubuntu 18.04, enabling the pinned Linux engine also downloads the matching Ubuntu `libc6_2.39-0ubuntu8.12` archive for AMD64 or ARM64. The client verifies the Ubuntu archive digest, extracts ten runtime objects and the copyright notice into the user's private compatibility directory, and verifies the individual objects before each launch. The Node worker and the Node children it starts use the private ELF loader. The application and other processes continue using the system libraries. Ubuntu 24.04 uses its native loader. An offline installation may place the exact archive named `libc6_2.39-0ubuntu8.12_{arm64,amd64}.deb` under the active identity's `Compatibility/dsh/` directory before enabling the engine. A corrupt archive, object or unexpected runtime file stops startup with a diagnostic.

For Linux Desktop SDK integration tests, use the full Linux asset tree for the target CPU from this build or from a verified Ubuntu package. When reusing a prepared tree, run `<BUILD>/dunlin-install-assets SOURCE DESTINATION x64|arm64` after building that target with the Linux Makefile so it receives the same format and checksum checks as a packaged build. A macOS asset tree with Linux esbuild substituted still contains Mach-O modules and causes the Cordis tool test to fail during plugin context collection.

The upstream package comes from Ubuntu's signed noble-updates index. Matching source and licensing information are available from [Ubuntu's glibc 2.39-0ubuntu8.12 release](https://launchpad.net/ubuntu/+source/glibc/2.39-0ubuntu8.12). This source tree and its application package distribute only the digest pins and loader integration.

## Display checks

New ordinary chats made in GTK start without a working folder. Use **设置工作区…**
above the message field to choose a folder, then confirm the preview. Once linked,
**更改工作区…** shows the current path on hover, and **清除工作区…** restores chat
without a folder. Without a folder, chat and non-directory capabilities remain
available. File, shell and directory inventory tools depend on a valid binding.
Folder changes preserve the conversation, draft, model and existing files.
Project chats keep their project binding and existing relink workflow. Existing
ordinary chats keep their saved paths until explicitly changed.

Install the headless display and accessibility tools in the test environment:

```sh
sudo apt-get install xvfb xauth weston dbus-x11 at-spi2-core python3-pyatspi
make -C dunlin-copilot/linux check-backend
```

This opens the application on Xvfb and on a headless Weston compositor. Each check uses its own D-Bus session and temporary application directory. It navigates the actual GTK window through AT-SPI. Install `xserver-xorg-core xserver-xorg-video-dummy` and set `DUNLIN_XSERVER=xorg` to run the X11 check on an Xorg virtual display and the Wayland check on a nested Weston compositor with an input seat and software rendering. A desktop using the Xorg server can also run `GDK_BACKEND=x11 python3 dunlin-copilot/linux/tests/native_backend.py build/linux/dunlin-copilot`; an active Wayland desktop can use `GDK_BACKEND=wayland`.

The optional workspace regression uses Xvfb, Openbox, and xdotool. It opens
the production client with temporary data and a loopback model, drives the
GTK folder chooser, then reads the saved chat and verifies the actual model
tool results. Run `tests/optional_workspace.py <app> <desktop-so> temporary-access`
with Python inside that isolated X11 and D-Bus session. This checks the default
workspace and path-request tool set without a project binding. The older
`current` fixture retains the historical zero-file-tool assertions.
