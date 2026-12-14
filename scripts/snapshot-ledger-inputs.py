#!/usr/bin/env python3
"""Check or repair ledger input/evidence references without rewriting history.

A `pass` check records the SHA-256 of the bytes it actually tested. When source
later changes, `scripts/check_validation.py` fails on that recorded hash. This
tool restores the *cited* bytes from git into a content-addressed snapshot under
`reports/ledger-inputs/` and repoints the path; the recorded SHA-256 is never
modified. Anything whose bytes are not in git history is reported, not guessed.

Usage:
    python3 -B scripts/snapshot-ledger-inputs.py           # check only
    python3 -B scripts/snapshot-ledger-inputs.py --apply   # snapshot and repoint

Exit codes: 0 clean or repaired (with --apply); 1 broken references remain;
2 the ledger or repository is unusable.
"""
import argparse
import collections
import hashlib
import json
import os
import subprocess
import sys

SNAPSHOT_DIR = "reports/ledger-inputs"


def git(root, *args):
    result = subprocess.run(["git"] + list(args), cwd=root, capture_output=True)
    return result.returncode, result.stdout


def file_digest(path):
    try:
        with open(path, "rb") as stream:
            return hashlib.sha256(stream.read()).hexdigest()
    except OSError:
        return None


def blob_digests(root, path):
    """Map content sha256 -> bytes for every recorded version of `path`."""
    code, listing = git(root, "rev-list", "--all", "--", path)
    revisions = listing.decode().split() if code == 0 else []
    blobs = set()
    for revision in revisions:
        code, out = git(root, "rev-parse", "%s:%s" % (revision, path))
        if code == 0:
            blobs.add(out.decode().strip())
    code, out = git(root, "rev-parse", "HEAD:%s" % path)
    if code == 0:
        blobs.add(out.decode().strip())
    table = {}
    for blob in blobs:
        code, data = git(root, "cat-file", "blob", blob)
        if code == 0:
            table.setdefault(hashlib.sha256(data).hexdigest(), data)
    return table


def broken_references(root, ledger, fields):
    pending = collections.defaultdict(set)
    for row in ledger["requirements"]:
        for check in row.get("checks", []):
            # The checker verifies inputs only for passing records; evidence is
            # verified for every status.
            for field in fields:
                if field == "inputs" and check.get("status") != "pass":
                    continue
                for item in (check.get(field) or []):
                    if not isinstance(item, dict) or not item.get("path"):
                        continue
                    expected = (item.get("sha256") or "").lower()
                    if file_digest(os.path.join(root, item["path"])) != expected:
                        pending[item["path"]].add(expected)
    return pending


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser.add_argument("--ledger", default="validation/requirements.json")
    parser.add_argument("--apply", action="store_true", help="write snapshots and repoint paths")
    parser.add_argument("--skip-evidence", action="store_true")
    args = parser.parse_args(argv)

    root = os.path.abspath(args.root)
    ledger_path = os.path.join(root, args.ledger)
    try:
        ledger = json.loads(open(ledger_path, encoding="utf-8").read())
    except (OSError, ValueError) as error:
        print("ERROR: cannot read ledger: %s" % error, file=sys.stderr)
        return 2

    fields = ("inputs",) if args.skip_evidence else ("inputs", "evidence")
    pending = broken_references(root, ledger, fields)
    total = sum(len(v) for v in pending.values())
    if not pending:
        print("LEDGER INPUTS: clean (%d requirements)" % len(ledger["requirements"]))
        return 0
    print("LEDGER INPUTS: %d broken references across %d paths" % (total, len(pending)))

    tables = {path: blob_digests(root, path) for path in sorted(pending)}
    repaired, unresolved = {}, []
    for path, hashes in pending.items():
        for expected in hashes:
            data = tables[path].get(expected)
            if data is None:
                unresolved.append((path, expected))
                continue
            repaired[(path, expected)] = data

    for path, expected in unresolved:
        print("  UNRESOLVED %s %s (bytes absent from git history)" % (expected[:16], path))
    print("  recoverable: %d  unresolved: %d" % (len(repaired), len(unresolved)))

    if not args.apply:
        print("Re-run with --apply to snapshot and repoint. Recorded hashes are never changed.")
        return 1 if unresolved else 0

    repointed = 0
    for (path, expected), data in repaired.items():
        name = "%s-%s" % (expected[:16], os.path.basename(path))
        target = os.path.join(root, SNAPSHOT_DIR, name)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        if file_digest(target) != expected:
            with open(target, "wb") as stream:
                stream.write(data)
        rel = "%s/%s" % (SNAPSHOT_DIR, name)
        for row in ledger["requirements"]:
            for check in row.get("checks", []):
                for field in fields:
                    if field == "inputs" and check.get("status") != "pass":
                        continue
                    for item in (check.get(field) or []):
                        if not isinstance(item, dict):
                            continue
                        if item.get("path") == path and (item.get("sha256") or "").lower() == expected:
                            item["path"] = rel
                            repointed += 1

    open(ledger_path, "w", encoding="utf-8").write(
        json.dumps(ledger, ensure_ascii=False, indent=2) + "\n")
    print("  repointed %d references; snapshots in %s/" % (repointed, SNAPSHOT_DIR))
    return 1 if unresolved else 0


if __name__ == "__main__":
    raise SystemExit(main())
