# macOS Worker guest build

The Apple Silicon Worker guest installs Alpine 3.24.4, Python 3.14.10 and
Node 26.13.0. It builds only the offline language-worker image. Xcode runs in a
separate toolchain on the macOS host.

When both cached files are absent, Xcode looks for the [current release](https://github.com/ailifelab/dunlin-c/releases/tag/macos-v0.4.1)
at `dist/macos/release-0.4.1/Dunlin-Copilot-0.4.1-arm64.dmg`. It only looks for
the 0.4.0 image in its corresponding release directory if the 0.4.1 file is absent.
The build checks the pinned digest for that version, mounts the image read-only,
verifies the signed application and checks both assets before publishing the
cache. It builds the helper from current sources. The earlier DMG with the same
0.4.1 label has a different digest. Replace it with the current download.
A corrupt image or partial cache fails the build.

To exercise cold recovery and reuse in an isolated directory, run these commands
from the repository root.

```sh
image=$(python3 -B scripts/worker-guest/restore.py --verified-image) &&
python3 -B tests/macos_worker_guest_image_stage.py --release-image "$image"
```

Place the exact files in [arm64.sha256](arm64.sha256) in a private input directory.
The Alpine miniroot comes from `v3.24/releases/aarch64` on the Alpine download
mirror. The APKs are in `v3.24/main/aarch64`. Node comes from the official
`dist/v26.13.0` directory. Keep a copy of the exact inputs in the release build
environment because the upstream package repository can remove old revisions.

The recipe requires Docker with Linux ARM64 support and the exact local Ubuntu
builder image ID in [build-macos-worker-guest.py](../build-macos-worker-guest.py).
The test environment calls that image `dunlin-gtk-test:24.04`. Provision the
verified image in the release environment before running the recipe. A rebuilt
image with the same tag has a different identity and requires review and a new
validation run.

```sh
python3 -B scripts/build-macos-worker-guest.py /path/to/verified-inputs /path/to/new-output
mkdir -p build/native-deps/worker-guest
install -m 644 /path/to/new-output/kernel build/native-deps/worker-guest/kernel
install -m 644 /path/to/new-output/initramfs.gz build/native-deps/worker-guest/initramfs.gz
(cd build/native-deps/worker-guest && shasum -a 256 -c ../../../scripts/worker-guest/default-assets.sha256)
```

The builder verifies the copied inputs, disables container networking, and mounts
only the selected sources and inputs as read-only. The output directory contains
the kernel, initramfs and `provenance.json` with their SHA-256 digests and input
identities. Without either source, a checkout can build the App with a missing
Worker warning and `run_code` is unavailable. To verify an explicit image pair,
set `DUNLIN_WORKER_GUEST_KERNEL` and `DUNLIN_WORKER_GUEST_RAMDISK` for that build.

## macOS archive format and verification

The cache must match one complete pair, either the recipe output from
[default-assets.sha256](default-assets.sha256) or the sealed 0.4.1 pair from
[bundled-assets.sha256](bundled-assets.sha256). The installed resources must
always match the sealed pair.
The cached image restored from 0.4.0 has one zero byte between gzip members two
and three. The [initramfs format](https://docs.kernel.org/driver-api/early-userspace/buffer-format.html)
allows padding between archives. [RFC 1952 §2.2](https://www.rfc-editor.org/rfc/rfc1952.html#section-2.2)
requires adjacent gzip members. With the gap, macOS gzip stops before the final
Python files and the Apple notary service reports an unpacking warning.

The C installer checks the exact input digest, removes that byte in its private
copy, and verifies the resulting digest before replacement. It leaves the cache,
kernel and all other images unchanged. The signed manifest covers the installed
bytes. Recovery builds append gzip members directly. Keep the alignment inside
each cpio archive and before uncompressed plugin packages.

Run `python3 -B tests/macos_worker_guest_archive.py` with the pinned cache to
check the conversion, system gzip, recovery append and custom image handling.
When replacing the image, review its provenance, both sets of pins, and the
[host layout](../../dunlin-compact/platform/macos/worker_guest_layout.h) together.
Validate script and plugin boots and inspect the final app and DMG notary logs
for unpacking warnings even when Apple returns `Accepted`.
