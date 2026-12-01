#!/usr/bin/env python3
"""Incremental Linux packaging ignores Finder metadata but rejects foreign code."""
from pathlib import Path
import subprocess,sys,tempfile
source=Path(sys.argv[1]).resolve();arch=sys.argv[2];installer=Path(__file__).resolve().parents[1]/'dunlin-copilot/linux/packaging/install_assets.py'
with tempfile.TemporaryDirectory(prefix='dunlin-linux-assets-') as tmp:
 dest=Path(tmp)/'output';dest.mkdir();(dest/'.DS_Store').write_bytes(b'owned Finder metadata')
 def run():return subprocess.run([sys.executable,str(installer),str(source),str(dest),arch],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,universal_newlines=True)
 accepted=run();assert accepted.returncode==0,accepted.stdout
 assert not (dest/'.DS_Store').exists()
 (dest/'unexpected.js').write_text('unlisted executable code')
 refused=run();assert refused.returncode and 'Stale files' in refused.stdout,refused.stdout
 assert (dest/'unexpected.js').read_text()=='unlisted executable code'
 print('PASS prepared Linux assets install despite Finder metadata; unlisted executable code still rejected')
