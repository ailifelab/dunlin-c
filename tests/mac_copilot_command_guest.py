"""Check the embedded Command's enclosing signature and helper seal."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


ENTRY = Path('Contents/MacOS/dunlin')
DIGEST = Path('Contents/Resources/dunlin-workspace-guest-job.sha256')
HELPER = Path('Contents/Helpers/dunlin-workspace-guest-job')
SMOKE = Path(__file__).with_name('mac_command_workspace_guest.py')


def check(entry, *template):
    subprocess.run([sys.executable, '-B', SMOKE, entry, *template], check=True)


def main():
    source, template = (Path(path).resolve(strict=True) for path in sys.argv[1:])
    check(source / ENTRY, template)

    with tempfile.TemporaryDirectory(prefix='copilot-guest-signatures-') as directory:
        root = Path(directory).resolve()
        loose = root / 'dunlin'
        shutil.copy2(source / ENTRY, loose)
        check(loose)

        for reason in ('wrong-parent', 'unsealed-entry', 'broken-digest', 'broken-helper'):
            fixture = root / (reason + '.app')
            shutil.copytree(source, fixture, symlinks=True)
            if reason == 'wrong-parent':
                subprocess.run(['/usr/bin/codesign', '--force', '--sign', '-', '--identifier',
                                'org.dunlin.unrelated', fixture], check=True)
                subprocess.run(['/usr/bin/codesign', '--verify', '--deep', '--strict', fixture], check=True)
            elif reason == 'unsealed-entry':
                (fixture / ENTRY).unlink()
                subprocess.run(['/usr/bin/codesign', '--force', '--sign', '-', fixture], check=True)
                shutil.copy2(source / ENTRY, fixture / ENTRY)
            elif reason == 'broken-digest':
                (fixture / DIGEST).write_bytes(b'tampered digest')
            else:
                (fixture / HELPER).write_bytes(b'tampered helper')
            check(fixture / ENTRY)
            print('PASS enclosing bundle refusal for', reason, flush=True)


if __name__ == '__main__':
    main()
