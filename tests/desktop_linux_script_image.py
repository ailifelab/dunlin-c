#!/usr/bin/env python3
"""Check the live Linux AMD64 compatibility engine's executable snapshot."""
import ctypes as C
import fcntl
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from desktop_skill_draft_management import SDK


def images():
    found = []
    for name in os.listdir('/proc/self/fd'):
        try:
            target = os.readlink('/proc/self/fd/' + name)
        except FileNotFoundError:
            continue
        if target == '/memfd:dunlin-node (deleted)':
            found.append(int(name))
    return found


def digest(stream):
    value = hashlib.sha256()
    for block in iter(lambda: stream.read(65536), b''):
        value.update(block)
    return value.hexdigest()


def reviewed_image(expected):
    descriptors = images()
    assert len(descriptors) == 1, descriptors
    fd = descriptors[0]
    # Bionic's Python 3.6 does not expose Linux's F_GET_SEALS.
    assert fcntl.fcntl(fd, getattr(fcntl, 'F_GET_SEALS', 1034)) & 15 == 15
    assert not os.get_inheritable(fd)
    with open('/proc/self/fd/' + str(fd), 'rb') as snapshot:
        assert digest(snapshot) == expected


sdk = SDK(sys.argv[1])
sdk.lib.dc_extensions_ptc_generation.argtypes = [C.c_void_p]
sdk.lib.dc_extensions_ptc_generation.restype = C.c_int64
sdk.lib.dc_extensions_ptc_open.argtypes = [C.c_void_p, C.c_int64, C.c_uint, C.c_uint64,
    C.c_void_p, C.POINTER(C.c_void_p), C.POINTER(C.c_void_p)]
sdk.lib.dc_extensions_ptc_open.restype = C.c_void_p
sdk.lib.dc_extensions_workflow_cleanup.argtypes = [C.c_void_p]
sdk.lib.dc_extensions_workflow_cleanup.restype = C.c_int
sdk.lib.dc_worker_close.argtypes = [C.c_void_p]
sdk.lib.dc_worker_close.restype = None

assets, node = (Path(arg).resolve() for arg in sys.argv[2:4])
with node.open('rb') as executable:
    expected = digest(executable)
    fd = executable.fileno()
    if fd != 4:
        os.dup2(fd, 4, inheritable=False)
    try:
        bad = subprocess.run(['/usr/libexec/dunlin-script-exec', '/workflow-node', '--version'],
                             pass_fds=(4,), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             timeout=10)
        assert bad.returncode == 126 and not bad.stdout, bad
    finally:
        if fd != 4:
            os.close(4)

def open_script(store, generation, expected_failure=None):
    home, failure = C.c_void_p(), C.c_void_p()
    worker = sdk.lib.dc_extensions_ptc_open(store, generation, 8000, 0, None,
                                           C.byref(home), C.byref(failure))
    try:
        if expected_failure:
            assert not worker and failure and C.string_at(failure).decode() == expected_failure
        else:
            assert worker and not failure, C.string_at(failure) if failure else None
    finally:
        if worker:
            sdk.lib.dc_worker_close(worker)
        if failure:
            sdk.lib.dc_free(failure)
        assert sdk.lib.dc_extensions_workflow_cleanup(home)


with tempfile.TemporaryDirectory(prefix='dunlin-script-image-') as root:
    target = Path(root) / 'selected-node'
    shutil.copy2(str(node), str(target))
    state = Path(root) / 'store'
    state.mkdir(mode=0o700)
    archive = os.environ.get('DUNLIN_TEST_GLIBC_DEB')
    if archive:
        compatibility = state / 'Compatibility'
        compatibility.mkdir(mode=0o700)
        runtime = compatibility / 'dsh'
        runtime.mkdir(mode=0o700)
        cached = runtime / Path(archive).name
        shutil.copyfile(archive, str(cached))
        cached.chmod(0o600)
    store = sdk.lib.dc_open(os.fsencode(state))
    assert store and not images()
    try:
        sdk.get(store, 'extensions.assets', path=str(assets))
        assert sdk.get(store, 'compat.enable', node=str(target))['state'] == 'ready'
        reviewed_image(expected)
        sdk.get(store, 'compat.disable')
        assert not images()
        assert sdk.get(store, 'compat.enable', node=str(target))['state'] == 'ready'
        reviewed_image(expected)
        generation = sdk.lib.dc_extensions_ptc_generation(store)
        assert generation > 0
        open_script(store, generation)
        original = target.stat()
        # The main engine itself can still be executing the selected file.
        # Replace its pathname while keeping the old open executable alive.
        replacement = target.with_name('replacement-node')
        shutil.copy2(str(target), str(replacement))
        with replacement.open('r+b') as executable:
            executable.seek(-1, os.SEEK_END)
            tail = executable.read(1)
            executable.seek(-1, os.SEEK_END)
            executable.write(bytes([tail[0] ^ 1]))
        os.utime(str(replacement), ns=(original.st_atime_ns, original.st_mtime_ns))
        os.replace(str(replacement), str(target))
        open_script(store, generation, 'workflow_engine_changed')
        reviewed_image(expected)
    finally:
        sdk.lib.dc_close(store)
    assert not images()
print('sealed bytes match the selected Node, disable and close release the descriptor')
