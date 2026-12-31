#!/usr/bin/env python3
"""Run owned macOS P2 storage/desktop pages and unchanged registry regressions.

Usage: python3 -B tests/macos_process_jobs_p2.py OWNED_STAGE REPORT [--sanitize] [--final]
Stage and report must exist; stage requires OWNER. No app/model/user data.
"""
from pathlib import Path
import hashlib
import json
import os
import platform
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
stage, report = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
assert platform.system() == 'Darwin' and (stage / 'OWNER').is_file()
assert report.is_relative_to(root / 'reports')
sanitize = '--sanitize' in sys.argv
mode = 'sanitize' if sanitize else 'normal'
if '--final' in sys.argv:
    mode += '-final'
out = stage / mode
out.mkdir()
flags = ['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Iinclude',
         '-Idesktop', '-Ibuild/native-deps/macos26/include']
if sanitize:
    flags += ['-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
env = dict(os.environ, TMPDIR=str(out), LC_ALL='C')
if sanitize:
    # Apple clang's runtime rejects detect_leaks=1 before main; retain ASan/UBSan.
    env.update(ASAN_OPTIONS='detect_leaks=0:abort_on_error=1',
               UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
logs = []


def run(command):
    command = list(map(str, command))
    p = subprocess.run(command, cwd=root, env=env, capture_output=True, text=True)
    logs.append(dict(command=command, exit_code=p.returncode,
                     sanitizer_environment={k: env[k] for k in ('ASAN_OPTIONS', 'UBSAN_OPTIONS') if k in env},
                     stdout=p.stdout, stderr=p.stderr))
    (report / f'{mode}.json').write_text(json.dumps(logs, indent=2) + '\n')
    print(p.stdout + p.stderr, end='', flush=True)
    if p.returncode:
        raise SystemExit(p.returncode)


jobs = 'modules/process_jobs/jobs.c'
hash_source = 'modules/content/hash.c'
jsonlib = 'build/native-deps/macos26/lib/libjson-c.a'
link = ['-Wl,-undefined,dynamic_lookup,-dead_strip', '-lsqlite3']
run(flags + ['tests/macos_process_jobs_p2.c', jobs, 'dunlin-compact/plugins/text.c',
             hash_source, jsonlib, *link, '-o', out / 'p2'])
run([out / 'p2', out / 'jobs.sqlite', report / f'{mode}.raw'])
run(flags + ['tests/process_jobs.c', jobs, hash_source, jsonlib, *link, '-o', out / 'registry'])
run([out / 'registry', '--registry-only'])
run(flags + ['-Dpthread_create=fixture_pthread_create', '-c', jobs,
             '-o', out / 'dispatch.o'])
run(flags + ['tests/process_job_dispatch.c', out / 'dispatch.o', hash_source,
             '-lsqlite3', '-o', out / 'dispatch'])
run([out / 'dispatch'])
old_include = out / 'old-include' / 'dunlin'
old_include.mkdir(parents=True)
legacy = 'tests/macos_process_jobs_p2_legacy.h'
(old_include / 'process_jobs.h').write_bytes((root / legacy).read_bytes())
run(flags + ['-dynamiclib', jobs, hash_source, '-lsqlite3', '-o', out / 'jobs.dylib'])
# Put the historical include directory before the candidate includes. This host
# never sees v2 declarations and loads the separately built new module at run time.
run(['cc', '-I' + str(old_include.parent), *flags[1:],
             'tests/macos_process_jobs_p2_abi.c', '-lsqlite3', '-o', out / 'old-host'])
run([out / 'old-host', out / 'jobs.dylib'])
files = [hash_source, 'modules/process_jobs/jobs_spool.h', 'modules/process_jobs/jobs.c', 'include/dunlin/process_jobs.h',
         'desktop/background_jobs.c', 'dunlin-compact/plugins/text.c',
         'tests/macos_process_jobs_p2.c', 'tests/macos_process_jobs_p2.py',
         'tests/process_jobs.c', 'tests/process_job_dispatch.c',
         'tests/macos_process_jobs_p2_abi.c', legacy, jsonlib]
(report / f'{mode}-identity.json').write_text(json.dumps(dict(
    environment=platform.platform(),
    inputs={f: hashlib.sha256((root / f).read_bytes()).hexdigest() for f in files},
    artifacts={str(f.relative_to(root)): hashlib.sha256(f.read_bytes()).hexdigest()
               for f in sorted(out.iterdir()) if f.is_file()},
    limits='Real commands in an independent C host; desktop adapter JSON pages. '
           'No native App/helper/model acceptance; no other platform execution; '
           'LeakSanitizer unsupported on this macOS runtime.'), indent=2) + '\n')
