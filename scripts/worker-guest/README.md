# macOS Worker guest build

The Apple Silicon Worker guest installs Alpine 3.24.4, Python 3.14.10 and
Node 26.13.0. It builds only the offline language-worker image. Xcode runs in a
separate macOS guest.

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
identities. The normal Xcode build checks the pinned digests before bundling both
files. A checkout without these cached inputs can build the App with a missing
Worker warning. Updating the pinned image needs a verified new provenance
record and matching `default-assets.sha256`. To verify an explicit image pair,
set `DUNLIN_WORKER_GUEST_KERNEL` and `DUNLIN_WORKER_GUEST_RAMDISK` for that build.
