"""对原始时限用例附加计时探针。不修改断言、时限或输入，原始错误以非零退出。"""
from pathlib import Path
import argparse
import csv
import ctypes as C
import hashlib
import json
import os
import sys
import tempfile
import time

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import desktop_context_summary_timeout as case
from desktop_provider_context_recovery import SDK

class Meter:
    def __init__(self,lib,sdk):
        self.dll=C.CDLL(str(lib.resolve()))
        p,s=C.c_void_p,C.c_char_p
        for fn,args,ret in [
           ("q22_mark",[C.c_int],None), ("q22_reset",[C.c_int]*3,None),
           ("q22_dump",[s],None), ("q22_register",[],C.c_int)]:
            f=getattr(self.dll,fn)
            f.argtypes=args
            f.restype=ret
        assert self.dll.q22_register()==0
        self.sdk=SDK(sdk)
        for name, signature in (
            ("dc_run_with_secret", [p,s,s,s,p,s]),
            ("dc_read_trajectory", [p,s])):
            f=getattr(self.sdk.lib,name)
            f.argtypes=signature
            f.restype=p
        self.real=self.sdk.lib.dc_run_with_secret
        self.sdk.lib.dc_run_with_secret=self.execute
        self.response=case.TimeoutPeer.response
        def watch(server,request,size):
            self.dll.q22_mark(len(server.server.requests))
            return self.response(server,request,size)
        case.TimeoutPeer.response=watch

    def execute(self,*args):
        self.dll.q22_mark(0)
        try:
            raw=self.real(*args)
        finally:
            self.dll.q22_mark(99)
        if raw:
            r=json.loads(C.string_at(raw))
            print("RESULT",r.get("status"),str(r.get("text",""))[:120],flush=True)
        return raw

    def dump(self,path):
        self.dll.q22_dump(os.fsencode(path))
        with path.open() as file:
            rows=list(csv.DictReader(file))
        intervals=[int(r['wall_us']) for r in rows if r['operation']=='sync' and int(r['stage'])<99]
        assert intervals
        print("TIMING",path.name,"sync",len(intervals),"sum_us",sum(intervals),"max_us",max(intervals),
              "arrivals_us",[int(r["start_us"]) for r in rows if r["operation"]=="mark"],flush=True)

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('lib',type=Path)
    parser.add_argument('sdk',type=Path)
    parser.add_argument('out',type=Path)
    parser.add_argument('--case',choices=['task','request','delayed'],default='task')
    parser.add_argument('--runs',type=int,default=1)
    parser.add_argument('--position',type=int,default=0)
    parser.add_argument('--at',type=int,default=3)
    parser.add_argument('--delay',type=int,default=0)
    ns=parser.parse_args()
    assert __debug__ and 0<=ns.delay<=4000 and 0<ns.runs<=100
    ns.out.mkdir(mode=0o700)
    for path in [ns.lib,ns.sdk,Path(case.__file__),Path(__file__)]:
        print(hashlib.sha256(path.read_bytes()).hexdigest(),path,flush=True)
    meter=Meter(ns.lib,ns.sdk)
    for i in range(ns.runs):
        with tempfile.TemporaryDirectory(prefix='q22-probe-') as temp:
            meter.dll.q22_reset(ns.at,ns.position,ns.delay)
            try:
                case.run(meter.sdk,Path(temp),'request' if ns.case=='request' else 'task',False,
                         delayed_poll=ns.case=='delayed')
            finally:
                meter.dump(ns.out/(str(i)+'.csv'))
    print('PASS original assertions',ns.runs)

if __name__=='__main__':
    main()
