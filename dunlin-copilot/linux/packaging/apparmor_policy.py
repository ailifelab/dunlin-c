"""Ubuntu-specific installed-host policy, outside the reusable C runtime."""
from pathlib import Path
import shutil


def stage_policy(stage, series):
    if series != '24.04':
        return
    stage = Path(stage)
    source = Path(__file__).resolve().parent
    target = stage / 'etc/apparmor.d/dunlin-copilot'
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source / 'dunlin-copilot.apparmor', target)
    target.chmod(0o644)
    meta = stage / 'DEBIAN'
    meta.mkdir(exist_ok=True)
    for name in ('postinst', 'postrm'):
        script = meta / name
        shutil.copyfile(source / ('apparmor-' + name), script)
        script.chmod(0o755)
    (meta / 'conffiles').write_text('/etc/apparmor.d/dunlin-copilot\n')
