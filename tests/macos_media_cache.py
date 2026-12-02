"""Compare the original and C macOS media validators on an isolated cache."""
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

repo = Path(__file__).resolve().parents[1]
if len(sys.argv) != 2:
    raise SystemExit('usage: macos_media_cache.py EXISTING_MEDIA_CACHE')
legacy_prefix = Path(sys.argv[1]).resolve(strict=True)
native_deps = repo/'build/native-deps/macos26'


def check(root):
    scripts = ['build-macos-deps.py', 'build-media-curl.py', 'patch-json-c.py',
               'build-macos-media.sh', 'macos-build-cache.h', 'macos-build-files.h', 'macos-media-cache.c']
    pins = ['vendor/native-macos/pins.json', 'vendor/native-macos/json-c-release-free.json',
            'vendor/media-curl/pin.json']
    for path in [*(f'scripts/{name}' for name in scripts), *pins]:
        dest = root/path
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(repo/path, dest)
    cache = root/'build/native-deps'
    native = cache/'macos26'
    shutil.copytree(native_deps, native)
    prefix = cache/legacy_prefix.name
    shutil.copytree(legacy_prefix, prefix)
    manifest = prefix/'manifest.json'
    original = manifest.read_bytes()
    archive = prefix/'lib/libcurl.a'
    digest = lambda path: sha256(path.read_bytes()).hexdigest()
    home = root/'home'
    scratch = root/'tmp'
    home.mkdir()
    scratch.mkdir()
    env = dict(os.environ, HOME=str(home), TMPDIR=str(scratch))


    def run(args, want=0, expected=None, extra_env=None):
        result = subprocess.run(args, cwd=root, capture_output=True, text=True, timeout=35, env=extra_env or env)
        assert result.returncode == want, (args, want, result)
        if expected is not None:
            assert result.stdout.strip() == str(expected), result
        if want:
            assert not result.stdout, result
        return result


    legacy = [sys.executable, '-B', 'scripts/build-media-curl.py']
    warm = ['sh', 'scripts/build-macos-media.sh', str(native)]
    run(legacy, expected=prefix)
    run(warm, expected=prefix)
    for artifact in json.loads(original)['artifacts']:
        assert digest(prefix/artifact['path']) == artifact['sha256']
    print(f'PASS same derived prefix {prefix.name}, same {len(json.loads(original)["artifacts"])} consumed hashes',flush=True)

    # Prove whether the warm wrapper took the producer path, without relying on timing.
    stub_dir = root/'producer-path'
    stub_dir.mkdir()
    stub = stub_dir/'python3'
    spy = root/'producer.called'
    stub.write_text('#!/bin/sh\nprintf "%s\\n" "$@" >> "$MEDIA_FIXTURE_PRODUCER"\nexit 43\n')
    stub.chmod(0o700)
    stub_env = dict(env, PATH=f'{stub_dir}:{env["PATH"]}', MEDIA_FIXTURE_PRODUCER=str(spy))
    run(warm, expected=prefix, extra_env=stub_env)
    assert not spy.exists()

    def change(case, update):
        document = json.loads(original)
        update(document)
        manifest.write_text(json.dumps(document))
        run(warm, want=2, extra_env=stub_env)
        assert not spy.exists() and json.loads(manifest.read_bytes()) == document
        print(f'PASS {case}: reject before producer', flush=True)
        manifest.write_bytes(original)

    document = json.loads(original)
    document['artifacts'] = [row for row in document['artifacts'] if row['path'] != 'include/curl/curl.h']
    manifest.write_text(json.dumps(document))
    run(legacy, expected=prefix)
    print('RED legacy omitted header: warm builder accepted incomplete manifest', flush=True)
    manifest.write_bytes(original)

    change('missing header record', lambda d: d.update(artifacts=[
        row for row in d['artifacts'] if row['path'] != 'include/curl/curl.h']))
    change('missing notices', lambda d: d.update(artifacts=[
        row for row in d['artifacts'] if row['path'] != 'COPYING']))
    change('empty manifest list', lambda d: d.update(artifacts=[]))
    change('duplicate artifact', lambda d: d['artifacts'].append(d['artifacts'][0]))
    change('wrong pin', lambda d: d['key'].update(pin='0'*64))
    change('wrong native-deps binding', lambda d: d['key'].update(native_dependencies='0'*64))
    change('wrong builder identity', lambda d: d['key'].update(builder='0'*64))
    change('foreign relative path', lambda d: d['artifacts'][0].update(path='../foreign'))
    change('wrong archive digest', lambda d: next(a for a in d['artifacts'] if a['path']=='lib/libcurl.a').update(sha256='0'*64))

    manifest.write_bytes(b'{"key":')
    run(warm, want=2, extra_env=stub_env)
    manifest.write_bytes(original)
    archive_original = archive.read_bytes()
    archive.write_bytes(archive_original[:-1])
    run(warm, want=2, extra_env=stub_env)
    archive.write_bytes(archive_original)
    print('PASS malformed manifest and changed archive reject before producer', flush=True)

    header = prefix/'include/curl/websockets.h'
    original_header = header.read_bytes()
    header.write_bytes(original_header+b'\n')
    run(warm, want=2, extra_env=stub_env)
    header.write_bytes(original_header)
    extra_header = header.parent/'unexpected.h'
    extra_header.touch()
    run(warm, want=2, extra_env=stub_env)
    extra_header.unlink()
    header.unlink()
    header.symlink_to(legacy_prefix/'include/curl/websockets.h')
    run(warm, want=2, extra_env=stub_env)
    header.unlink()
    header.write_bytes(original_header)
    manifest.unlink()
    external = root/'external-manifest'
    external.write_bytes(original)
    manifest.symlink_to(external)
    run(warm, want=2, extra_env=stub_env)
    manifest.unlink()
    assert not spy.exists()
    print('PASS modified header, untracked header, symlinked header and manifest: no producer', flush=True)
    run(warm, want=43, extra_env=stub_env)
    assert spy.read_text().splitlines() == ['-B', 'scripts/build-media-curl.py']
    spy.unlink()
    manifest.write_bytes(original)
    valid_prefix = cache/'fixture-preserved'
    prefix.rename(valid_prefix)
    run(warm, want=43, extra_env=stub_env)
    assert spy.read_text().splitlines() == ['-B', 'scripts/build-media-curl.py']
    spy.unlink()
    cache_only = ['sh', 'scripts/build-macos-media.sh', '--cache-only', str(native)]
    run(cache_only, want=3, extra_env=stub_env)
    assert not spy.exists()
    prefix.symlink_to(valid_prefix, target_is_directory=True)
    run(warm, want=2, extra_env=stub_env)
    prefix.unlink()
    assert not spy.exists()

    stub.write_text('#!/bin/sh\nprintf "unverified producer path\\n"\nexit 0\n')
    run(warm, want=3, extra_env=stub_env)
    stub.write_text('#!/bin/sh\n'
                    'mv "$MEDIA_FIXTURE_SAVED" "$MEDIA_FIXTURE_TARGET"\n'
                    'printf "unverified producer path\\n"\n')
    run(warm, expected=prefix, extra_env=dict(stub_env, MEDIA_FIXTURE_SAVED=str(valid_prefix),
                                            MEDIA_FIXTURE_TARGET=str(prefix)))
    assert manifest.read_bytes() == original and digest(archive) == digest(legacy_prefix/'lib/libcurl.a')
    print('PASS missing manifest or prefix dispatches legacy producer; cache-only, symlinks and no producer output fail closed', flush=True)
    print('PASS post-build verifier selects the real manifest and ignores producer stdout',flush=True)
    assert not list(scratch.iterdir()), "wrapper left scratch files"


with tempfile.TemporaryDirectory(prefix="dunlin-macos-media-cache.") as directory:
    check(Path(directory))
