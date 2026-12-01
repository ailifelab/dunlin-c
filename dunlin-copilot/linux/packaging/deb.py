#!/usr/bin/env python3
"""Package the installed client and Ubuntu-specific host integration."""
import argparse
import os
import re
from pathlib import Path
import subprocess
import tempfile
import shutil
from apparmor_policy import stage_policy

ROOT = Path(__file__).resolve().parents[3]
LINUX = ROOT / 'dunlin-copilot/linux'
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--build', type=Path, required=True)
args = parser.parse_args()
# Use the shared project version for ordinary builds. A release may select its
# own build number without changing the source used by local Xcode clients.
settings = (ROOT / 'dunlin-copilot/macos/Configuration/Base.xcconfig').read_text()
release_number = re.search(r'^MARKETING_VERSION\s*=\s*(\d+\.\d+\.\d+)\s*$', settings, re.MULTILINE)
if not release_number:
    raise SystemExit('Public desktop marketing version is missing')
build_number = os.environ.get('DUNLIN_DEB_BUILD_NUMBER')
if build_number is None:
    default = re.search(r'^CURRENT_PROJECT_VERSION\s*=\s*(\d+)\s*$', settings, re.MULTILINE)
    build_number = default.group(1) if default else ''
if not re.fullmatch(r'[1-9][0-9]*', build_number):
    raise SystemExit('Desktop package build number must be a positive decimal integer')
version = release_number.group(1) + '~dev.' + build_number
release = dict(line.rstrip().split('=', 1) for line in Path('/etc/os-release').read_text().splitlines() if '=' in line)
distribution, series = (release.get(k, '').strip('"') for k in ('ID', 'VERSION_ID'))
if distribution != 'ubuntu' or series not in ('18.04', '24.04'):
    raise SystemExit('Build the Ubuntu package on the matching supported release')
arch = subprocess.check_output(['dpkg', '--print-architecture'], universal_newlines=True).strip()
output = args.build.resolve()
# Stage on the build host temporary filesystem. A macOS bind mount can create
# Finder metadata while rmtree is traversing it, leaving ENOTEMPTY after a
# successful package build. The final DEB alone belongs in the shared output.
with tempfile.TemporaryDirectory(prefix='dunlin-deb-stage-') as tmp:
    stage = Path(tmp)
    subprocess.run(['make', 'install', 'BUILD=' + str(output), 'DESTDIR=' + str(stage), 'PREFIX=/usr'],
                   cwd=str(LINUX), check=True)
    # Ask dpkg for shared-library dependencies of the staged ELF files. The
    # internal shared object is delivered by this same package.
    source = stage / 'debian'
    source.mkdir()
    (source / 'control').write_text('Source: dunlin-copilot\nSection: utils\nPriority: optional\n'
        'Maintainer: AI Life Lab <ailifelab@users.noreply.github.com>\nStandards-Version: 4.1.4\n\n'
        'Package: dunlin-copilot\nArchitecture: any\nDescription: Dunlin Copilot GTK desktop client\n')
    (source / 'shlibs.local').write_text('libdunlin-desktop 1 dunlin-copilot\n')
    lib = stage / 'usr/lib/dunlin-copilot'
    # Inspection/debug information belongs in local build outputs. Strip only
    # the staged copies, including source paths from private build directories.
    subprocess.run(['strip', '--strip-unneeded', str(stage / 'usr/bin/dunlin-copilot'),
                    str(stage / 'usr/bin/dunlin'),
                    str(stage / 'usr/bin/dunlin-mcp'),
                    str(stage / 'usr/sbin/dunlin-admin-install'),
                    str(lib / 'libdunlin-desktop.so.1'),
                    str(stage / 'usr/libexec/dunlin-scoped-exec')], check=True)
    deps = subprocess.check_output(['dpkg-shlibdeps', '-O', '-l' + str(lib), '-xdunlin-copilot',
          '-e' + str(stage / 'usr/bin/dunlin-copilot'), '-e' + str(lib / 'libdunlin-desktop.so.1'),
          '-e' + str(stage / 'usr/bin/dunlin'),
          '-e' + str(stage / 'usr/bin/dunlin-mcp'),
          '-e' + str(stage / 'usr/sbin/dunlin-admin-install'),
          '-e' + str(stage / 'usr/libexec/dunlin-scoped-exec')],
          cwd=str(stage), universal_newlines=True).strip().split('=', 1)[1]
    shutil.rmtree(str(source))
    meta = stage / 'DEBIAN'
    meta.mkdir()
    stage_policy(stage, series)
    apparmor_dependency = ', apparmor (>= 4.0)' if series == '24.04' else ''
    webp_package = 'libwebp7' if series == '24.04' else 'libwebp6'
    (meta / 'control').write_text('Package: dunlin-copilot\nVersion: ' + version + '\nArchitecture: ' + arch +
        '\nX-Dunlin-Ubuntu-Series: ' + series +
        '\nSection: utils\nPriority: optional\nMaintainer: AI Life Lab <ailifelab@users.noreply.github.com>\n' +
        'Depends: ' + deps + ', ' + webp_package + ', libwebpdemux2, ca-certificates, tzdata, libatomic1, libstdc++6, bubblewrap (>= 0.2.1), librsvg2-common, adwaita-icon-theme, shared-mime-info, fonts-wqy-microhei' + apparmor_dependency + '\n'
        'Recommends: gnome-keyring, xdg-desktop-portal, xdg-desktop-portal-gtk\n'
        'Suggests: python3 (>= 3.8)\n'
        'Description: Dunlin Copilot GTK desktop client\n')
    archive = output / ('dunlin-copilot_' + version + '_' + arch + '.deb')
    archive = archive.with_name(archive.stem + '_ubuntu' + series + '.deb')
    subprocess.run(['dpkg-deb', '--root-owner-group', '--build', str(stage), str(archive)], check=True)
    print(str(archive))
