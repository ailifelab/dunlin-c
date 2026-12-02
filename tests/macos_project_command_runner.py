"""Launch the signed C runner with owned workspace and lifetime channels."""
import ctypes as C
import fcntl
import os
from pathlib import Path
import select
import shutil
import signal
import socket
import subprocess
import sys
import time


def bookmark(path):
    cf = C.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
    ptr = C.c_void_p
    cf.CFURLCreateFromFileSystemRepresentation.argtypes = [ptr, C.c_char_p, C.c_long, C.c_bool]
    cf.CFURLCreateFromFileSystemRepresentation.restype = ptr
    cf.CFURLCreateBookmarkData.argtypes = [ptr, ptr, C.c_ulong, ptr, ptr, ptr]
    cf.CFURLCreateBookmarkData.restype = ptr
    cf.CFDataGetBytePtr.argtypes, cf.CFDataGetBytePtr.restype = [ptr], ptr
    cf.CFDataGetLength.argtypes, cf.CFDataGetLength.restype = [ptr], C.c_long
    cf.CFRelease.argtypes, cf.CFRelease.restype = [ptr], None
    raw = os.fsencode(path)
    url = cf.CFURLCreateFromFileSystemRepresentation(None, raw, len(raw), True)
    assert url
    try:
        data = cf.CFURLCreateBookmarkData(None, url, 0, None, None, None)
        assert data
        try:
            return C.string_at(cf.CFDataGetBytePtr(data), cf.CFDataGetLength(data))
        finally:
            cf.CFRelease(data)
    finally:
        cf.CFRelease(url)


def high(fd):
    replacement = fcntl.fcntl(fd, fcntl.F_DUPFD_CLOEXEC, 12)
    os.close(fd)
    return replacement


def pipe():
    read, write = os.pipe()
    return high(read), high(write)


class Run:
    def __init__(self, binaries, workspace, grant, command):
        bookmark_read, bookmark_write = pipe()
        lifetime_read, self.lifetime = pipe()
        self.settlement, settlement_write = pipe()
        self.output, output_write = pipe()
        cwd = high(os.open(workspace, os.O_RDONLY | os.O_DIRECTORY))
        child_ends = (bookmark_read, cwd, lifetime_read, settlement_write, output_write)
        mappings = zip(child_ends, (3, 4, 5, 6, 1))
        actions = [(os.POSIX_SPAWN_DUP2, fd, target) for fd, target in mappings]
        actions.append((os.POSIX_SPAWN_DUP2, output_write, 2))
        try:
            self.pid = os.posix_spawn(binaries[0], [*map(str, binaries), *map(str, command)],
                {"PATH":"/usr/bin:/bin", "DUNLIN_FIXTURE_SECRET":"owned-marker"},
                file_actions=actions)
        finally:
            for fd in child_ends:
                os.close(fd)
        try:
            assert os.write(bookmark_write, grant) == len(grant)
        finally:
            os.close(bookmark_write)

    def __enter__(self):
        return self

    def cancel(self):
        if self.lifetime is not None:
            os.close(self.lifetime)
            self.lifetime = None

    def frame(self, state, status):
        assert select.select([self.settlement], [], [], 8)[0]
        actual = os.read(self.settlement, 5)
        if actual != bytes([68, 67, 1, state, status]):
            available = select.select([self.output], [], [], .1)[0]
            output = os.read(self.output, 4096) if available else b""
            raise AssertionError((actual, state, status, output))

    def line(self):
        assert select.select([self.output], [], [], 8)[0]
        return os.read(self.output, 4096)

    def finish(self, code):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid:
                self.pid = None
                if code is not None:
                    assert os.WIFEXITED(status) and os.WEXITSTATUS(status) == code, status
                return
            time.sleep(.02)
        raise AssertionError("runner did not settle")

    def __exit__(self, *_):
        self.cancel()
        for fd in (self.settlement, self.output):
            os.close(fd)
        if self.pid is not None:
            try:
                self.finish(None)
            finally:
                if self.pid is not None:
                    os.kill(self.pid, signal.SIGKILL)
                    os.waitpid(self.pid, 0)


def absent(pid):
    return subprocess.run(["/bin/ps", "-o", "stat=", "-p", str(pid)],
                          capture_output=True, text=True).stdout.strip()[:1] in ("", "Z")


def exercise(root, runner, node):
    project, adjacent = root / "workspace", root / "adjacent"
    project.mkdir(mode=0o755)
    adjacent.mkdir(mode=0o700)
    (project / "fixture.mjs").write_text("export const fixture = 1;\n")
    (adjacent / "marker.txt").write_text("external owned test data\n")
    grant = bookmark(project)
    shell = ("/bin/sh", "-c",
             'test -z "${DUNLIN_FIXTURE_SECRET:-}" && test -r fixture.mjs && '
             'test ! -r "$1/marker.txt" && ! (printf owned > "$1/written.txt") 2>/dev/null && '
             'printf owned > written.txt && printf "fixture output\\n" && exit 7',
             "owned", adjacent)
    with Run(runner, project, grant, shell) as run:
        run.frame(1, 0)
        run.frame(2, 7)
        assert run.line() == b"fixture output\n"
        run.finish(0)
    assert (project / "written.txt").read_text() == "owned"
    assert not (adjacent / "written.txt").exists()
    print("PASS actual Shell stayed in the bound project, blocked adjacent read/write, observed clean environment and exact nonzero status")

    with Run(runner, project, grant, (node, "--check", "fixture.mjs")) as run:
        run.frame(1, 0)
        run.frame(2, 0)
        run.finish(0)
    print("PASS installed Homebrew Node checked real project JavaScript inside the signed helper")

    (project / "package.json").write_text('{"scripts":{"test":"node --check fixture.mjs"}}\n')
    with Run(runner, project, grant, ("/bin/sh", "-c", "npm test")) as run:
        run.frame(1, 0)
        run.frame(2, 0)
        assert b"node --check fixture.mjs" in run.line()
        run.finish(0)
    print("PASS npm test launched its actual project script and local Node")

    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        target = str(listener.getsockname()[1])
        with Run(runner, project, grant, ("/usr/bin/nc", "-z", "-w", "2", "127.0.0.1", target)) as run:
            run.frame(1, 0)
            run.frame(2, 1)
            run.finish(0)
        assert not select.select([listener], [], [], 0)[0]
    print("PASS a listening loopback peer received no connection")

    for pinned, data in ((adjacent, grant), (project, b"invalid bookmark")):
        with Run(runner, pinned, data, ("/bin/sh", "-c", "printf wrong > refused.txt")) as run:
            run.frame(4, 126)
            run.finish(126)
    for directory in (project, adjacent):
        assert not (directory / "refused.txt").exists()
    print("PASS mismatched directory identity and malformed bookmark refused before dispatch")

    with Run(runner, project, grant, ("/bin/sh", "-c",
        '/bin/sleep 29 & printf "%s\\n" "$!"; wait')) as run:
        run.frame(1, 0)
        child = int(run.line())
        assert not absent(child)
        run.cancel()
        run.frame(3, 0)
        run.finish(125)
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline and not absent(child):
            time.sleep(.02)
        assert absent(child)
    print("PASS lifetime pipe closure cancelled the command and its in-group subprocess")


if __name__ == "__main__":
    assert sys.platform == "darwin"
    root = Path(sys.argv[1]).resolve(strict=True)
    runner = Path(sys.argv[2]).resolve(strict=True)
    supervisor = Path(sys.argv[3]).resolve(strict=True)
    assert runner.is_relative_to(root) and supervisor.is_relative_to(root)
    assert (root / "OWNER").read_text().strip() == "Owner Codex DEV-03 C project command runner"
    node = shutil.which("node")
    assert node and node.startswith("/opt/homebrew/")
    exercise(root, (supervisor, runner), node)
