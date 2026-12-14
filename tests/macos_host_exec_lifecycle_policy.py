#!/usr/bin/env python3
"""Behavioral plan contract: only Compose up gains detached lifecycle semantics."""
import argparse,ctypes,json,os
from pathlib import Path
p=argparse.ArgumentParser();p.add_argument('sdk',type=Path);p.add_argument('workspace',type=Path);p.add_argument('report',type=Path);a=p.parse_args();lib=ctypes.CDLL(str(a.sdk.resolve()));ptr=ctypes.c_void_p
lib.json_tokener_parse.argtypes=[ctypes.c_char_p];lib.json_tokener_parse.restype=ptr
lib.json_object_to_json_string_ext.argtypes=[ptr,ctypes.c_int];lib.json_object_to_json_string_ext.restype=ctypes.c_char_p
lib.json_object_put.argtypes=[ptr];lib.dc_host_action_plan.argtypes=[ctypes.c_int,ctypes.c_char_p,ptr,ctypes.POINTER(ctypes.c_char_p)];lib.dc_host_action_plan.restype=ptr
root=os.open(a.workspace.resolve(),os.O_RDONLY|os.O_DIRECTORY);rows=[]
cases=[(['compose','up'],['compose','up','--detach']),(['compose','-f','compose.yml','up','owned'],['compose','up','--detach','owned']),(['compose','--progress','plain','-f','compose.yml','up','--build'],['compose','--progress','plain','up','--detach','--build']),(['compose','--profile','up','config'],['compose','--profile','up','config']),(['compose','up','-d'],['compose','up','-d']),(['compose','up','--detach'],['compose','up','--detach']),(['compose','up','--detach=true'],['compose','up','--detach=true']),(['compose','up','--','owned'],['compose','up','--detach','--','owned']),(['compose','up','--detach=false'],None),(['compose','down'],['compose','down']),(['compose','ps'],['compose','ps']),(['compose','logs'],['compose','logs']),(['compose','logs','--follow'],['compose','logs','--follow']),(['compose','config'],['compose','config']),(['compose','run','owned','up'],['compose','run','owned','up']),(['network','ls'],['network','ls']),(['compose','up',*['owned']*126],None)]
try:
 for words,expected in cases:
  source=lib.json_tokener_parse(json.dumps(words).encode());why=ctypes.c_char_p();plan=lib.dc_host_action_plan(root,b'/usr/local/bin/docker',source,ctypes.byref(why));observed=json.loads(lib.json_object_to_json_string_ext(plan,0)) if plan else None;lib.json_object_put(source);lib.json_object_put(plan)
  row=dict(argv=words,expected=expected,observed=observed,error=why.value.decode() if why.value else None);rows.append(row);a.report.write_text(json.dumps(rows,indent=2)+'\n');assert (observed['argv'] if observed else None)==expected,row
 print('PASS detached up idempotence, global options/terminator, explicit false refusal, existing bounds, untouched other subcommands')
finally:os.close(root)
