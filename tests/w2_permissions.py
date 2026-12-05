#!/usr/bin/env python3
"""W2 current native C checks. Does not run the App, models or effect commands.

The existing SDK supplies dependencies only. The tested project adapter, Compact
tools, classifier and Runtime are compiled directly from the current checkout.
No native/model acceptance can be inferred from injected route flags.
"""
import argparse
import ctypes as C
import datetime
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import platform
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SOURCES = ["tests/w2_permissions.c", "desktop/project_files.c",
           "dunlin-compact/platform/tools.c", "dunlin-compact/platform/readonly_command.c",
           "dunlin-compact/runtime/runtime.c", "tests/mac_desktop_remote_command_policy.c"]


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--sdk", type=Path, required=True)
    p.add_argument("--stage", type=Path, required=True)
    p.add_argument("--report", type=Path, required=True)
    args = p.parse_args()
    assert sys.platform == "darwin", "macOS native check only"
    stage = args.stage.resolve(strict=True)
    assert (stage / "OWNER").is_file()
    report = args.report.resolve(strict=True)
    assert not (report / "results.json").exists(), "Retain earlier run; use a new report path"
    work = stage / "work"
    work.mkdir()
    (work / "visible.txt").write_text("owned W2 read observation\n")
    sdk = args.sdk.resolve(strict=True)
    inputs = {s: sha(ROOT / s) for s in SOURCES + [
        "tests/w2_permissions.py", "desktop/desktop.c", "desktop/persistent_shell.h",
        "tests/mac_desktop_remote_command_policy.py", "tests/mac_desktop_remote_command_policy.c"]}
    identity = dict(observed_at=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                    environment=platform.platform(), sdk=str(sdk), sdk_sha256=sha(sdk), inputs=inputs,
                    scope="native current C admission and host observation; injected executor flags; no App/model")
    (report / "identity.json").write_text(json.dumps(identity, indent=2) + "\n")
    library = stage / "w2-permissions.dylib"
    command = ["cc", "-dynamiclib", "-Wl,-undefined,dynamic_lookup", "-std=c11",
               "-D_DARWIN_C_SOURCE", "-Wall", "-Wextra", "-I" + str(ROOT / "include"),
               "-I" + str(ROOT / "desktop"), "-I" + str(ROOT / "build/native-deps/macos26/include")]
    command += [str(ROOT / s) for s in SOURCES] + ["-o", str(library)]
    compiled = subprocess.run(command, capture_output=True, text=True)
    (report / "compile.json").write_text(json.dumps(dict(command=command,
        exit_code=compiled.returncode, stdout=compiled.stdout, stderr=compiled.stderr), indent=2) + "\n")
    assert compiled.returncode == 0, compiled.stderr
    dependency = C.CDLL(str(sdk), mode=C.RTLD_GLOBAL)
    native = C.CDLL(str(library))
    observe = native.dc_w2_observe
    observe.argtypes = [C.c_char_p, C.c_char_p, C.c_int, C.c_char_p, C.c_char_p, C.c_int]
    observe.restype = C.c_void_p
    native.dc_w2_free.argtypes = [C.c_void_p]
    rows = []

    def check(label, route, policy, name, arguments, expected, dispatch=False):
        raw = json.dumps(arguments, separators=(",", ":")).encode()
        pointer = observe(os.fsencode(work), policy.encode(), route, name.encode(), raw, dispatch)
        assert pointer
        try:
            actual = json.loads(C.string_at(pointer))
        finally:
            native.dc_w2_free(pointer)
        passed = expected(actual)
        rows.append(dict(label=label, route=route, project_policy=policy, tool=name,
                         arguments=arguments, actual=actual, passed=passed))

    def readonly(o):
        if (o["status"], o["approval"], o["effect"], o.get("call_status")) != (0, 0, 0, 0):
            return False
        receipt = json.loads(o["receipt"])
        return len(receipt["hostObservations"]) >= 2

    def python_unavailable(o):
        # Contract correction: zero-approval recognition does not manufacture a
        # version observation. This bridge injects NO authenticated runner.
        if (o["status"], o["approval"], o["effect"], o.get("call_status")) != (0, 0, 0, 14):
            return False
        receipt = json.loads(o["receipt"])
        return (receipt["error"] == "executor_unavailable" and
                receipt["effectApplied"] is False and
                receipt["unexecutedSegment"] == 0 and
                receipt["hostObservations"] == [])

    for route in (1, 0, -1):
        for command in ("command -v sh; command -v dunlin_w2_missing_7625; pwd",
                        "ls; pwd -P; test -d .",
                        "python --version; python3 --version; pwd",
                        "command -v dunlin_w2_missing_7625 && pwd; echo probe-end"):
            for name, arguments in (("shell", dict(command=command)),
                                    ("exec", dict(executable="/bin/sh", argv=["-c", command]))):
                check("compound observation", route, "ask", name, arguments,
                      python_unavailable if command.startswith("python --version;") else readonly, True)
        for command in ("pwd; echo data > w2-forbidden", "pwd; printf forbidden",
                        "pwd; echo $(id)", "pwd; python3 -c 'print(1)'",
                        "command -v sh; ssh fixture-host mkdir /srv/app"):
            check("non-inventory not dispatched", route, "ask", "shell", dict(command=command),
                  lambda o: o["status"] != 0 or (o["approval"] == 1 and o["effect"] == 1), True)
        for policy in ("readOnly", "noTools"):
            for name, arguments in (("shell", dict(command="pwd; echo should-not-run")),
                                    ("write_file", dict(path="w2-forbidden", text="no")),
                                    ("mkdir_workspace", dict(path="w2-forbidden"))):
                check("project policy dominates", route, policy, name, arguments,
                      lambda o: o["status"] != 0, True)

    spec = importlib.util.spec_from_file_location("g3_cases", ROOT / "tests/mac_desktop_remote_command_policy.py")
    g3 = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(g3)
    authorize = native.dc_test_remote_command_policy
    authorize.argtypes = [C.c_char_p, C.c_char_p, C.c_char_p, C.c_int, C.POINTER(g3.Observation)]
    authorize.restype = C.c_int
    for mode in range(3):
        for case in g3.cases():
            observation = g3.Observation()
            raw = json.dumps(case["arguments"], separators=(",", ":")).encode()
            assert authorize(os.fsencode(work), case["name"].encode(), raw, mode, C.byref(observation)) == 1
            actual = {k: getattr(observation, k) for k in ("status", "approval", "effect", "requests", "authorized")}
            actual["error"] = observation.error.decode()
            if case["expected"] == "ask":
                passed = (actual["status"], actual["approval"], actual["effect"], actual["requests"], actual["authorized"]) == (
                    0, 1, 1, 0 if mode == 2 else 1, 1 if mode == 2 else 0)
            else:
                passed = actual["status"] in (3, 15) and actual["requests"] == 0 and actual["authorized"] == 0 and case["reason"].lower() in actual["error"].lower()
            rows.append(dict(label="existing G3 policy and permission authorization", permission_mode=mode,
                             case=case, actual=actual, passed=passed))
    observations = [r for r in rows if r["label"] == "compound observation"]
    for first in (r for r in observations if r["route"] == 1):
        equivalent = [r for r in observations if r["tool"] == first["tool"] and r["arguments"] == first["arguments"]]
        assert len(equivalent) == 3
        assert all(r["actual"] == first["actual"] for r in equivalent), "Route-dependent host observation"
    native.dc_w2_shell_supported.restype = C.c_int
    supported = native.dc_w2_shell_supported()
    unchanged = all(sha(ROOT / s) == digest for s, digest in inputs.items())
    failures = [r for r in rows if not r["passed"]]
    result = dict(rows=rows, count=len(rows), failures=len(failures),
                  macos_persistent_pool_supported=bool(supported), inputs_unchanged=unchanged,
                  library_sha256=sha(library),
                  persistent_acceptance="unverified by this focused matrix: registration is checked; stateful shell behavior needs the separate signed-host integration tests",
                  native_model_acceptance="unverified: no native/model requests in W2")
    (report / "results.json").write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n")
    assert unchanged, "Source drift during run; retain this run and coordinate revalidation"
    assert not (work / "w2-forbidden").exists()
    assert not failures, json.dumps(failures, indent=2)
    assert supported == 1, "Current macOS SDK must register the native persistent shell backend"
    print(f"PASS {len(rows)} current native C admission/observation cases; macOS persistent backend registered; no stateful shell/App/model acceptance from this matrix")
    # Keep SDK dependency alive until after the tested library's calls.
    assert dependency


if __name__ == "__main__":
    main()
