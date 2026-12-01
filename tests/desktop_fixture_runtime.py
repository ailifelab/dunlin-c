"""Platform-correct options for isolated optional-runtime acceptance.
Linux exercises the production checksum-pinned, explicitly approved install path;
macOS reuses the existing explicit test runtime. No user runtime is overwritten.
"""
import os,platform,sys

def node_options():
 selected=os.environ.get('DUNLIN_TEST_NODE')
 if selected:return {'node':selected}
 if sys.platform=='darwin':return {'node':'/opt/homebrew/bin/node'}
 return {'confirmUpgrade':True}

def runtime_directory():
 machine=platform.machine();arch='arm64' if machine in ('aarch64','arm64') else 'x64'
 return 'node-26.13.0-'+('darwin' if sys.platform=='darwin' else 'linux')+'-'+arch

def python_executable():
 return os.environ.get('DUNLIN_TEST_PLUGIN_PYTHON',sys.executable)
