from run import debug,bundle
"""检测冷启动与设置页的已保存值核对能否读取同一旧格式，不调用保存。"""
from run import repo,out,cli,sdk,sha
import os,sys,subprocess,tempfile,shlex,json
from pathlib import Path

assert __debug__ and sys.platform=='darwin'
os.umask(0o077)
sys.argv=[__file__,str(cli),str(sdk)]
sys.path.insert(0,str(repo/'tests'))
from cli_desktop_prefs import seed,show
src=(out/'Host.generated.swift').read_text()
hook='    restoreDesktopSettings()\n    precondition((try? Data(contentsOf:file))==original)'
assert src.count(hook)==1
src=src.replace(hook,hook+'''
    if phase=="legacy-readback" {
      let expected=CommandLine.arguments[3]
      precondition(error.isEmpty && generalPreferences.defaultPermissionMode==expected)
      let general=PreferenceSnapshot.general(generalPreferences,theme,showReasoning).read(in:directory)
      let context=PreferenceSnapshot.context(contextPreferences).read(in:directory)
      print("restoreDesktopSettings",expected,"general",general as Any,"context",context as Any)
      if general != [] || context != [] { exit(2) }
      return
    }
''')
path=out/'Readback.generated.swift'
path.write_text(src)
binary=out/'.work/Readback'
cmd=['swiftc','-swift-version','5','-parse-as-library','-I','dunlin-copilot/macos/Sources/CDesktop','-Xcc','-Iinclude',str(path),str(debug),'-Xlinker','-rpath','-Xlinker',str(bundle),'-o',str(binary)]
print(sha(path),shlex.join(cmd))
subprocess.run(cmd,check=True)
print(sha(binary),sha(cli),sha(sdk))
bad=[]
with tempfile.TemporaryDirectory(dir=out/'.work') as folder:
    root=seed(Path(folder))
    for old in [True,False]:
        for mode in ('agent','full-access','request'):
            value=dict(general=dict(defaultPermissionMode=mode))
            if not old:
                value.update(profileID="",theme="system",showReasoning=False)
            raw=json.dumps(value,separators=(',',':')).encode()
            file=root/'settings.json'
            file.write_bytes(raw)
            assert show(root)['settings']['default-permission']==mode
            print('CLI',mode,'old',old,'input',raw)
            proc=subprocess.run([str(binary),str(root),'legacy-readback',mode],timeout=12,cwd=folder)
            assert file.read_bytes()==raw and proc.returncode in (0,2)
            if proc.returncode: bad.append((old,mode))
print('mismatch',bad)
assert not bad,'同一私有文件启动成功但设置核对未通过'
