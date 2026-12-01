#!/usr/bin/env python3
"""Actual private optional-engine install/reuse, no model or user state."""
import ctypes as C
import json
import pathlib
import sys
import tempfile
import shutil

lib=C.CDLL(str(pathlib.Path(sys.argv[1]).resolve()))
P,S=C.c_void_p,C.c_char_p
for name,args,result in [('dc_open',[S],P),('dc_close',[P],None),('dc_free',[P],None),('dc_extensions_call',[P,S,P],P)]:
    f=getattr(lib,name);f.argtypes=args;f.restype=result
assets=pathlib.Path(sys.argv[2]).resolve()
with tempfile.TemporaryDirectory(prefix='dunlin-engine-reuse-') as tmp:
    private=pathlib.Path(tmp)/'private';private.mkdir(mode=0o700)
    if len(sys.argv)>3:
        # Seed a known compatible executable into the normal private install
        # location (macOS test host already has the pinned Node). No user runtime
        # is modified, and C still performs the real version/worker handshake.
        import platform
        platform_name='darwin-arm64' if sys.platform=='darwin' else 'linux-'+('arm64' if platform.machine() in ['arm64','aarch64'] else 'x64')
        directory=private
        for component in ['Compatibility','dsh','node-26.13.0-'+platform_name]:
            directory=directory/component;directory.mkdir(mode=0o700)
        shutil.copyfile(pathlib.Path(sys.argv[3]).resolve(),directory/'node');(directory/'node').chmod(0o700)
    handle=lib.dc_open(str(private).encode());assert handle
    def request(op,**kw):
        raw=lib.dc_extensions_call(handle,json.dumps(dict(op=op,**kw)).encode(),None);assert raw
        try:r=json.loads(C.string_at(raw))
        finally:lib.dc_free(raw)
        assert r['ok'],r
        return r.get('data')
    try:
        request('extensions.assets',path=str(assets))
        # No selected external path: use the checksum-pinned private installation.
        initial=request('compat.enable',confirmUpgrade=True)
        expected=pathlib.Path(initial['node']).resolve();assert expected.is_file(),initial
        private_root=private.resolve()
        assert expected.is_relative_to(private_root) if hasattr(pathlib.Path,'is_relative_to') else str(expected).startswith(str(private_root)+'/'),initial
        for i in range(3):
            request('compat.disable')
            candidate=request('compat.detect')
            assert candidate['action']=='reuse' and pathlib.Path(candidate['node']).resolve()==expected,candidate
            assert pathlib.Path(candidate['node']).is_file(),candidate
            current=request('compat.enable')
            assert current['enabled'] and current['healthy'] and pathlib.Path(current['node']).resolve()==expected,current
        request('compat.disable')
        print('PASS three actual private-engine disable/detect/re-enable cycles retain exact regular executable path and healthy handshake')
    finally:lib.dc_close(handle)
