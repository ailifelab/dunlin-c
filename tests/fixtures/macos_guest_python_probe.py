"""Probe the actual Python extension permission and resource APIs in the VM."""
import os
from pathlib import Path
import socket
import subprocess


def denied(operation):
    try:
        operation()
    except PermissionError:
        return True
    return False


def activate(api, _config):
    def run(args):
        if args.get('stall'):
            while True:
                pass
        path = Path('scratch')
        path.write_text('private')
        resources = api.resources()
        return {
            'uid': os.geteuid(),
            'package': Path(__file__).with_name('allowed.txt').read_text(),
            'scratch': path.read_text(),
            'outside': denied(lambda: Path('/opt/dunlin/opaque.txt').read_text()),
            'packageWrite': denied(lambda: Path(__file__).with_name('allowed.txt').write_text('unsafe')),
            'socket': denied(lambda: socket.socket(socket.AF_INET, socket.SOCK_STREAM)),
            'spawn': denied(lambda: subprocess.run(['/bin/true'], check=True)),
            'resource': api.read_resource(resources[0][0], 0, resources[0][1]).decode()
        }

    api.register_command('probe', run)
