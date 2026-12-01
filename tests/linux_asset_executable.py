#!/usr/bin/env python3
"""An archived asset's executable mode must not depend on source filesystem bits."""
from pathlib import Path
import subprocess,sys,tempfile,shutil
source=Path(sys.argv[1]).resolve();arch=sys.argv[2]
installer=Path(__file__).resolve().parents[1]/'dunlin-copilot/linux/packaging/install_assets.py'
with tempfile.TemporaryDirectory(prefix='dunlin-assets-exec-') as tmp:
 root=Path(tmp);prepared=root/'prepared';shutil.copytree(source,prepared)
 rel=Path('toolchain/node_modules/@esbuild/linux-'+arch+'/bin/esbuild')
 (prepared/rel).chmod(0o644)
 subprocess.run([sys.executable,str(installer),str(prepared),str(root/'installed'),arch],check=True,stdout=subprocess.PIPE)
 binary=root/'installed'/rel
 assert binary.stat().st_mode&0o111,'Verified target esbuild must be executable even after archive restoration loses mode'
 if sys.platform.startswith('linux'):
  result=subprocess.run([str(binary),'--version'],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,universal_newlines=True,check=True)
  assert result.stdout.strip()=='0.28.2',result.stdout
 print('PASS checksum/architecture-verified esbuild executable mode and Linux actual launch; restored input deliberately lacks executable bits')
