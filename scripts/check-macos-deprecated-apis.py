#!/usr/bin/env python3
"""Reject retired macOS isolation APIs in active product sources."""

from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
CHECKER = Path(__file__).resolve()
SOURCE_ROOTS = tuple(ROOT / part for part in (
    "dunlin-compact", "desktop", "dunlin-command", "dunlin-copilot/macos",
    "modules", "include", "scripts"))
SUFFIXES = {".c", ".h", ".inc", ".m", ".mm", ".swift", ".sh", ".py"}
FORBIDDEN = ("sandbox_init", "sandbox-exec")


def scan(source_roots):
    findings = []
    for source_root in source_roots:
        if not source_root.is_dir():
            continue
        for path in source_root.rglob("*"):
            if not path.is_file() or path.resolve() == CHECKER or path.suffix not in SUFFIXES:
                continue
            try:
                lines = path.read_text(encoding="utf-8").splitlines()
            except UnicodeDecodeError:
                continue
            for number, line in enumerate(lines, 1):
                if any(token in line for token in FORBIDDEN):
                    try:
                        label = path.relative_to(ROOT)
                    except ValueError:
                        label = path
                    findings.append(f"{label}:{number}:{line.strip()}")
    return findings


def main():
    findings = scan(SOURCE_ROOTS)
    if findings:
        print("retired macOS isolation API found:", file=sys.stderr)
        print("\n".join(findings), file=sys.stderr)
        return 1
    print("PASS: no retired macOS isolation APIs in active sources")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
