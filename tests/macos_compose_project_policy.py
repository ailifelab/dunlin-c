"""Classify real workspace files through the signed app's compiled Compose policy."""
import ctypes as C
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory


def check(library, scratch):
    sdk = C.CDLL(str(library))
    sdk.dc_docker_compose_plan.argtypes = [C.c_int, C.c_char_p, C.POINTER(C.c_char_p)]
    sdk.dc_docker_compose_plan.restype = C.c_void_p
    sdk.dc_docker_automatic_plan.argtypes = [C.c_void_p, C.c_char_p]
    sdk.json_object_put.argtypes = [C.c_void_p]
    work = scratch / "work"
    work.mkdir()
    (work / "Dockerfile").write_text("FROM scratch\n")
    (work / "public").mkdir()
    (work / "public" / "entry").touch()
    (work / "linked").symlink_to(scratch)
    write = {"type": "bind", "source": "./public", "target": "/data"}
    long_port = {"host_ip": "::1", "published": "47123", "target": 8080, "protocol": "tcp"}
    cases = [
        ("IPv4 loopback", {"ports": ["127.0.0.2:47123:8080/udp"]}, True),
        ("IPv6 loopback", {"ports": ["[::1]:47123:8080"]}, True),
        ("long IPv6 loopback", {"ports": [long_port]}, True),
        ("mixed publications", {"ports": [long_port, "47123:8080"]}, False),
        ("all interfaces", {"ports": [dict(long_port, host_ip="0.0.0.0")]}, False),
        ("IPv6 any", {"ports": ["[::]:47123:8080"]}, False),
        ("unspecified host", {"ports": [8080]}, False),
        ("project rw", {"volumes": [write]}, True),
        ("project ro", {"volumes": [dict(write, read_only=True)]}, True),
        ("parent traversal", {"volumes": [dict(write, source="../")]}, False),
        ("symlink source", {"volumes": [dict(write, source="./linked")]}, False),
        ("project build", {"build": "."}, True),
        ("outside context", {"build": ".."}, False),
        ("outside Dockerfile", {"build": {"context": ".", "dockerfile": "../Dockerfile"}}, False),
        ("retag global image", {"build": ".", "image": "unrelated:latest"}, False),
        ("privileged", {"privileged": True}, False),
    ]
    root = os.open(work, os.O_RDONLY | os.O_DIRECTORY)
    try:
        for name, fields, expected in cases:
            service = dict(fields)
            if "build" not in service:
                service["image"] = "ubuntu:24.04"
            (work / "compose.yml").write_text(json.dumps({"services": {"sample": service}}))
            reason = C.c_char_p()
            plan = sdk.dc_docker_compose_plan(root, b"compose.yml", C.byref(reason))
            try:
                automatic = bool(plan and sdk.dc_docker_automatic_plan(plan, C.create_string_buffer(65)))
                assert automatic == expected, (name, automatic, reason.value)
            finally:
                sdk.json_object_put(plan)
            print("PASS", name)
    finally:
        os.close(root)


if __name__ == "__main__":
    with TemporaryDirectory(dir=sys.argv[2]) as directory:
        check(Path(sys.argv[1]).resolve(), Path(directory))
