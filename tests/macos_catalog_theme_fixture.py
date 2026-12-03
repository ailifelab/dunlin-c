"""Generate offline signed catalog revisions for the macOS withdrawal check."""
import json
from pathlib import Path
import sys

from desktop_catalog_bundle_fixture import create_archive, encode, signed, signer

fixture = Path(sys.argv[1])
fixture.mkdir()
manifest = dict(protocol="dunlin.extension", major=1, packageId="owned-theme",
                version="1.0.0", displayName="Fixture theme", kind="theme",
                engines={"dunlin": "desktop@1", "host": "native-theme"},
                platforms=["macos"], architectures=["arm64"], capabilities=[],
                requires=[], dependencies=[], theme={"scheme": "dark", "tokens": {"accent": "#4960A2"}})
entry, archive = create_archive("https://catalog.invalid", manifest, {"dunlin.json": encode(manifest)})
entry["description"] = "Fixture theme"
withdrawals = [dict(packageId="owned-theme", version="1.0.0", reason="owned fixture withdrawal")]
valid = signed(2, [entry], withdrawals)
rejected = json.loads(valid)
signature = rejected["signature"]
rejected["signature"] = ("A" if signature[0] != "A" else "B") + signature[1:]
for name, value in {
    "public-key": signer.public,
    "archive.json": archive.decode(),
    "initial.json": signed(1, [entry]),
    "valid.json": valid,
    "malformed.json": signed(2, [dict(entry, description={"unexpected": True})], withdrawals),
    "bad-signature.json": json.dumps(rejected),
}.items():
    (fixture / name).write_text(value, encoding="utf-8")
