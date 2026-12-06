#!/usr/bin/env python3
"""只读检查验证账本及证据；不执行 command，也不证明产品功能正确。"""

import argparse
from datetime import datetime
import hashlib
import json
from pathlib import Path
import re
import sys


STATUSES = ("pass", "fail", "unverified", "not_applicable")


class ValidationError(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise ValidationError(message)


def object_fields(value, allowed, label):
    require(isinstance(value, dict), f"{label}: expected an object")
    require(not set(value) - set(allowed), f"{label}: unknown fields")


def nonempty_text(value, label):
    require(isinstance(value, str) and bool(value.strip()), f"{label}: expected nonempty text")


def nonempty_list(value, label):
    require(isinstance(value, list) and bool(value), f"{label}: expected a nonempty list")


def relative_path(value, label):
    nonempty_text(value, label)
    path = Path(value)
    require("\x00" not in value and not path.is_absolute() and ".." not in path.parts,
            f"{label}: expected a project-relative path without '..'")
    return path


def project_file(root, value, label):
    path = relative_path(value, label)
    try:
        resolved = (root / path).resolve(strict=True)
        resolved.relative_to(root)
    except (OSError, RuntimeError, ValueError) as error:
        raise ValidationError(f"{label}: missing file or path escapes root") from error
    require(resolved.is_file(), f"{label}: expected an existing regular file")
    return resolved


def file_digest(path):
    digest = hashlib.sha256()
    size = 0
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
            size += len(chunk)
    return digest.hexdigest(), size


def artifacts(root, value, label, evidence=False, verify_files=True):
    nonempty_list(value, label)
    for index, item in enumerate(value):
        location = f"{label}[{index}]"
        object_fields(item, ("path", "sha256"), location)
        relative_path(item.get("path"), f"{location}.path")
        expected = item.get("sha256")
        require(isinstance(expected, str) and re.fullmatch(r"[0-9a-fA-F]{64}", expected),
                f"{location}.sha256: expected 64 hexadecimal characters")
        if verify_files:
            path = project_file(root, item["path"], f"{location}.path")
            actual, size = file_digest(path)
            require(actual == expected.lower(), f"{location}: SHA-256 mismatch for {item['path']}")
            require(not evidence or size > 0, f"{location}: evidence file is empty")


def timestamp(value, label):
    nonempty_text(value, label)
    try:
        parsed = datetime.fromisoformat(value[:-1] + "+00:00" if value.endswith("Z") else value)
        require(parsed.tzinfo is not None and parsed.utcoffset() is not None,
                f"{label}: ISO datetime must include a timezone")
    except ValueError as error:
        raise ValidationError(f"{label}: expected an ISO datetime with timezone") from error


def check_record(root, check, label, verify_files=True):
    object_fields(check, ("id", "kind", "environment", "command", "status", "reason",
                          "observed_at", "exit_code", "inputs", "evidence"), label)
    for field in ("id", "kind", "environment", "command"):
        nonempty_text(check.get(field), f"{label}.{field}")
    status = check.get("status")
    require(isinstance(status, str) and status in STATUSES, f"{label}: invalid status")
    if status != "pass" or "reason" in check:
        nonempty_text(check.get("reason"), f"{label}.reason")
    if status == "pass" or "observed_at" in check:
        timestamp(check.get("observed_at"), f"{label}.observed_at")
    if status == "pass" or "exit_code" in check:
        code = check.get("exit_code")
        require(type(code) is int, f"{label}.exit_code: expected an integer, not boolean")
        require(status != "pass" or code == 0, f"{label}: passing check must have exit_code 0")
    for field in ("inputs", "evidence"):
        if status == "pass" or field in check:
            # 非通过记录可引用历史输入；失败日志本身仍须保持完整。
            verify_artifact = verify_files and (status == "pass" or field == "evidence")
            artifacts(root, check.get(field), f"{label}.{field}", evidence=field == "evidence",
                      verify_files=verify_artifact)


def unique_json_object(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f"JSON: duplicate key {key!r}")
        result[key] = value
    return result


def invalid_json_constant(value):
    raise ValidationError(f"JSON: invalid constant {value}")


def inspect_ledger(root, ledger, only):
    path = project_file(root, ledger, "ledger")
    try:
        document = json.loads(path.read_text(encoding="utf-8"),
                              object_pairs_hook=unique_json_object,
                              parse_constant=invalid_json_constant)
    except (UnicodeError, json.JSONDecodeError, RecursionError) as error:
        raise ValidationError(f"ledger: invalid JSON ({error})") from error
    object_fields(document, ("schema_version", "scope", "requirements"), "ledger")
    require(type(document.get("schema_version")) is int and document["schema_version"] == 1,
            "ledger: unsupported schema_version (expected 1)")
    nonempty_text(document.get("scope"), "ledger.scope")
    rows = document.get("requirements")
    nonempty_list(rows, "ledger.requirements")
    ids = set()
    selected_ids = set(only) if only is not None else None
    for index, row in enumerate(rows):
        label = f"requirements[{index}]"
        object_fields(row, ("id", "source", "acceptance", "implementation", "checks",
                            "disposition", "limitation_document"), label)
        for field in ("id", "source", "acceptance"):
            nonempty_text(row.get(field), f"{label}.{field}")
        require(row["id"] not in ids, f"{label}: duplicate requirement id {row['id']!r}")
        ids.add(row["id"])
        verify_files = selected_ids is None or row["id"] in selected_ids
        nonempty_list(row.get("implementation"), f"{label}.implementation")
        for item in row["implementation"]:
            if verify_files:
                project_file(root, item, f"{label}.implementation")
            else:
                relative_path(item, f"{label}.implementation")
        nonempty_list(row.get("checks"), f"{label}.checks")
        check_ids = set()
        for check in row["checks"]:
            check_record(root, check, f"{label}.checks", verify_files=verify_files)
            require(check["id"] not in check_ids, f"{label}: duplicate check id {check['id']!r}")
            check_ids.add(check["id"])
        # A release disposition describes a failed contract; it never changes
        # the check statuses or the readiness calculation below.
        if "disposition" in row or "limitation_document" in row:
            require(row.get("disposition") == "known_limitation",
                    f"{label}.disposition: expected known_limitation")
            limitation_path = row.get("limitation_document")
            relative_path(limitation_path, f"{label}.limitation_document")
            if verify_files:
                project_file(root, limitation_path, f"{label}.limitation_document")
            require(any(check.get("status") == "fail" for check in row["checks"]),
                    f"{label}: known_limitation must retain a failing check")
    selected_ids = ids if selected_ids is None else selected_ids
    require(bool(selected_ids), "selection: no requirements selected")
    require(not selected_ids - ids, f"selection: unknown requirement ids {sorted(selected_ids - ids)}")
    selected = [row for row in rows if row["id"] in selected_ids]
    counts = {status: 0 for status in STATUSES}
    blockers = []
    for row in selected:
        statuses = [check["status"] for check in row["checks"]]
        for status in statuses:
            counts[status] += 1
        if "pass" not in statuses or any(status not in ("pass", "not_applicable") for status in statuses):
            blockers.append(row["id"])
    return {
        "metadata": "PASS",
        "scope": document["scope"],
        "selected_requirements": [row["id"] for row in selected],
        "unselected_requirements": [row["id"] for row in rows if row["id"] not in selected_ids],
        "checks": counts,
        "recorded_scope_ready": not blockers,
        "blocked_requirements": blockers,
        "limits": ("Metadata and selected file integrity only. Unselected records receive structural "
                   "validation; their files are not verified. Non-pass input hashes describe historical "
                   "inputs and are not compared with current files. Commands were not executed; "
                   "functional or product correctness is not proven."),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=str(Path(__file__).resolve().parents[1]))
    parser.add_argument("--ledger", default="validation/requirements.json",
                        help="ledger path relative to root")
    parser.add_argument("--only", action="append", help="select requirement id; repeatable")
    parser.add_argument("--ready", action="store_true", help="require complete recorded validation for the selected scope")
    args = parser.parse_args(argv)
    try:
        root = Path(args.root).resolve(strict=True)
        require(root.is_dir(), "root: expected an existing directory")
        report = inspect_ledger(root, args.ledger, args.only)
    except (ValidationError, OSError, ValueError, RuntimeError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 2
    print(json.dumps(report, ensure_ascii=False, indent=2))
    if args.ready and not report["recorded_scope_ready"]:
        print("NOT READY: selected requirements lack complete passing records.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
