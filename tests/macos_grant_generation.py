"""Compile the production Swift revoke bridge against the isolated desktop test library."""
from pathlib import Path
import subprocess
import sys

library = Path(sys.argv[1]).resolve(strict=True)
out = Path(sys.argv[2]).resolve()
out.mkdir(mode=0o700)
source = Path("dunlin-copilot/macos/Sources")
store = (source / "DunlinApp/Agent/GrantStore.swift").read_text()
models = store[store.index("struct PlatformGrant:"):store.index("private struct RevocationAttempt:")]
secret = store[store.index("private struct RemoteAccountSecret:"):store.index("extension WorkspaceStore {", store.index("private struct RemoteAccountSecret:"))]
bridge = store[store.index("  func revokePlatformGrant("):store.index("\n}\n\nstruct PlatformGrantList:")]
probe = (out / "Probe.swift")
probe.write_text(Path("tests/macos_grant_generation.swift").read_text() + models + secret
                 + "extension WorkspaceStore {\n" + bridge + "\n}\n")
subprocess.run(["xcrun", "swiftc", "-swift-version", "5", "-parse-as-library",
                "-I", str(source / "CDesktop"), "-Xcc", "-Iinclude", "-Xcc",
                "-I/opt/homebrew/opt/json-c/include", str(probe), str(library),
                "-lsqlite3", "-o", str(out / "probe")], check=True)
subprocess.run([str(out / "probe"), str(out / "root")], check=True, timeout=30)
