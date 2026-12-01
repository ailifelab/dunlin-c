#!/usr/bin/env python3
"""Build a signed standalone Dunlin Command app at a new output path."""
import argparse
import os
from pathlib import Path
import platform
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile

from macos_workspace_runner import HELPERS, seal_helper, verify_digest
from macos_vault_profile import COMMAND_APP_ID, read_vault_profile


ROOT = Path(__file__).resolve().parents[1]
GUEST = next(helper for helper in HELPERS if helper.name == 'dunlin-workspace-guest-job')
IDENTIFIER = COMMAND_APP_ID
DEPLOYMENT = '26.0'


def build(output, identity, profile=None, desktop_sdk=None):
    subprocess.run([sys.executable, '-B', ROOT / 'scripts/check-macos-deprecated-apis.py'],
                   cwd=ROOT, check=True)
    env = dict(os.environ, MACOSX_DEPLOYMENT_TARGET=DEPLOYMENT)
    deps = Path(subprocess.check_output(
        [sys.executable, '-B', ROOT / 'scripts/build-macos-deps.py'],
        cwd=ROOT, text=True).strip())
    build_root = ROOT / 'build'
    with tempfile.TemporaryDirectory(prefix='command-build-', dir=build_root) as workspace, \
            tempfile.TemporaryDirectory(prefix='.dunlin-command-', dir=output.parent) as destination:
        objects = Path(workspace).relative_to(ROOT)
        desktop_options = ['DESKTOP_SDK=']
        pcre2_notice = None
        if desktop_sdk:
            media = (ROOT / 'build/native-deps/media-current').resolve()
            desktop_libs = [
                deps / 'lib/libjson-c.a', media / 'lib/libcurl.a',
                deps / 'lib/libssl.a', deps / 'lib/libcrypto.a',
            ]
            if any(not library.is_file() for library in desktop_libs):
                raise ValueError('Desktop SDK link dependencies are missing')
            if any(any(character.isspace() for character in str(path))
                   for path in (desktop_sdk, *desktop_libs)):
                raise ValueError('Desktop SDK and link dependency paths must contain no whitespace')
            notice = desktop_sdk / 'PCRE2-LICENSE.txt'
            if notice.is_file():
                pcre2_notice = notice
            else:
                symbols = subprocess.check_output(
                    ['xcrun', 'nm', '-gU', desktop_sdk / 'libdunlin-desktop.a'], text=True)
                if re.search(r'(?m)\s_pcre2_compile_8$', symbols):
                    raise ValueError('Desktop SDK containing PCRE2 must include PCRE2-LICENSE.txt')
            desktop_options = [
                f'DESKTOP_SDK={desktop_sdk}', 'DESKTOP_SDK_LIBRARY=libdunlin-desktop.a',
                'DESKTOP_LIBS=' + ' '.join(map(str, desktop_libs)) +
                ' -framework SystemConfiguration -framework Security -framework CoreFoundation'
                ' -framework CoreServices -framework ImageIO -framework CoreGraphics -lsqlite3 -lxml2 -liconv -lz -lm',
            ]
        subprocess.run(['make', f'BUILD={objects}', f'JSON_C_PREFIX={deps}', *desktop_options,
                        'CFLAGS=-O2 -g -std=c11 -Wall -Wextra -Wpedantic -Werror=deprecated-declarations',
                        str(objects / 'dunlin')], cwd=ROOT, env=env, check=True)

        app = Path(destination) / output.name
        contents = app / 'Contents'
        entry = contents / 'MacOS/dunlin'
        entry.parent.mkdir(parents=True)
        shutil.copy2(ROOT / objects / 'dunlin', entry)
        version = subprocess.check_output([entry, '--version'], text=True).strip()
        (contents / 'Info.plist').write_bytes(plistlib.dumps(dict(
            CFBundleIdentifier=IDENTIFIER, CFBundleName='Dunlin Command',
            CFBundleExecutable=entry.name, CFBundlePackageType='APPL',
            CFBundleShortVersionString=version, CFBundleVersion=version,
            LSMinimumSystemVersion=DEPLOYMENT)))
        licenses = contents / 'Resources/ThirdParty'
        licenses.mkdir(parents=True)
        shutil.copyfile(deps / 'licenses/json-c.txt', licenses / 'json-c-MIT.txt')
        if pcre2_notice:
            shutil.copyfile(pcre2_notice, licenses / 'PCRE2-LICENSE.txt')

        helper = contents / 'Helpers' / GUEST.name
        subprocess.run(['sh', ROOT / 'scripts/build-macos-workspace-guest-host.sh', helper],
                       check=True, env=env)
        signature = ['/usr/bin/codesign', '--force', '--options', 'runtime', '--sign', identity]
        if identity != '-':
            signature.append('--timestamp')
            subprocess.run(signature + ['--identifier', GUEST.identifier,
                                         '--entitlements', GUEST.entitlements, helper], check=True)
        seal_helper(app, GUEST)
        grants = []
        if profile:
            (contents / 'embedded.provisionprofile').write_bytes(profile.content)
            entitlements = Path(workspace) / 'command.entitlements'
            entitlements.write_bytes(plistlib.dumps(profile.entitlements))
            grants = ['--entitlements', entitlements]
        subprocess.run(signature + ['--identifier', IDENTIFIER, *grants, app], check=True)
        subprocess.run(['/usr/bin/codesign', '--verify', '--strict', '--deep',
                        f'-R=identifier "{IDENTIFIER}"', app], check=True)
        verify_digest(app, helper, GUEST)
        if profile:
            claims = subprocess.check_output(
                ['/usr/bin/codesign', '-d', '--entitlements', '-', '--xml', app],
                stderr=subprocess.PIPE)
            if (plistlib.loads(claims) != profile.entitlements or
                    (contents / 'embedded.provisionprofile').read_bytes() != profile.content):
                raise RuntimeError('signed Command vault claims differ from preflight')

        # Reserve the destination exclusively before publishing the signed tree.
        output.mkdir()
        try:
            contents.rename(output / contents.name)
        except OSError:
            output.rmdir()
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='new .app path in an existing directory')
    parser.add_argument('--identity', default='-', help='codesign identity (default: local ad hoc)')
    parser.add_argument('--vault-profile', type=Path, help='Developer ID profile for org.dunlin.command')
    parser.add_argument('--desktop-sdk', type=Path, help='directory containing the macOS static Desktop SDK')
    options = parser.parse_args()
    if platform.system() != 'Darwin' or platform.machine() != 'arm64':
        parser.error('Dunlin Command guest packaging requires native macOS ARM64')
    output = options.output.parent.resolve() / options.output.name
    if output.suffix != '.app' or not output.parent.is_dir() or os.path.lexists(output):
        parser.error('output must be a new .app path in an existing directory')
    profile = None
    desktop_sdk = options.desktop_sdk.resolve() if options.desktop_sdk else None
    if desktop_sdk and not (desktop_sdk / 'libdunlin-desktop.a').is_file():
        parser.error('--desktop-sdk must contain libdunlin-desktop.a')
    if options.vault_profile:
        if not desktop_sdk:
            parser.error('--vault-profile requires --desktop-sdk for background credential access')
        certificate = options.identity.upper()
        if not re.fullmatch(r'[A-F0-9]{40}', certificate):
            parser.error('--vault-profile requires a Developer ID Application certificate SHA-1 as --identity')
        identities = subprocess.check_output(
            ['/usr/bin/security', 'find-identity', '-v', '-p', 'codesigning'], text=True)
        match = re.search(
            rf'^\s*\d+\)\s+{certificate}\s+"Developer ID Application:[^\r\n"]*\(([A-Z0-9]{{10}})\)"',
            identities, re.M)
        if not match:
            parser.error('the specified certificate is not an installed valid Developer ID Application identity')
        try:
            profile = read_vault_profile(options.vault_profile, match[1], certificate, IDENTIFIER)
        except (ValueError, OSError, subprocess.CalledProcessError) as error:
            parser.error(str(error))
    build(output, options.identity, profile, desktop_sdk)
    print(output)


if __name__ == '__main__':
    main()
