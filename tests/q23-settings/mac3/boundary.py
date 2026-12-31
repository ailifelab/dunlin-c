"""离线复验私有偏好核对、陈旧网页设置与合成凭据撤销。"""
import os,sys,subprocess,tempfile,shlex
from pathlib import Path
from run import cli,sdk,debug,out,bundle,repo,sha
work=out/'.work'
assert sys.platform=='darwin' and __debug__ and Path(os.environ['HOME'])==work/'home'
src=(out/'Host.generated.swift').read_text()
mark='    await s.run(phase)'
assert src.count(mark)==1
src=src.replace(mark,'''    if phase=="privacy" {
      let dir=s.directory
      s.restoreForTest()
      let expected=CommandLine.arguments[3]
      precondition((expected=="reject") == !s.error.isEmpty)
      let a=PreferenceSnapshot.general(s.generalPreferences,s.theme,s.showReasoning).read(in:dir)
      let b=PreferenceSnapshot.context(s.contextPreferences).read(in:dir)
      if expected=="private" {
        precondition(a==[] && b==[])
        let changed=PreferenceSnapshot.general(s.generalPreferences,"dark",!s.showReasoning).read(in:dir)
        precondition(changed?.count==2)
      } else { precondition(a==nil && b==nil) }
      print("PASS restore",s.error.isEmpty,"saved",a as Any,b as Any)
    } else if phase=="vault" {
      let first=Web(store:s), second=Web(store:s)
      await second.offline(first)
    } else {
      await s.run(phase)
    }''')
src=src.replace('  func change(enable:Bool) async {','''  func offline(_ first:Web) async {
    refresh()
    await store.wait("读取初始版本"){settings?.revision==0}
    await first.change(enable:true)
    update(nil)
    await store.wait("过期拒绝"){!working && settings?.revision==1}
    precondition(settings?.enabled==1 && message.contains("设置已变更"))
    key="synthetic-only"
    update("SYNTHETIC-REJECT")
    await store.wait("凭据保存拒绝"){!working && settings?.revision==1}
    precondition(key.isEmpty && message.contains("无法更新") && settings?.enabled==1)
    await change(enable:false)
    precondition(message=="已停用。")
    print("PASS swift stale, unavailable vault, unchanged revision, cleared input, explicit disable")
  }
  func change(enable:Bool) async {''')
p=out/'Boundary.generated.swift'
p.write_text(src+'\nextension WorkspaceStore { func restoreForTest() { restoreDesktopSettings() } }\n')
exe=work/'Boundary'
cmd=['swiftc','-swift-version','5','-parse-as-library','-I','dunlin-copilot/macos/Sources/CDesktop','-Xcc','-Iinclude',str(p),str(debug),'-Xlinker','-rpath','-Xlinker',str(bundle),'-o',str(exe)]
print(sha(p),shlex.join(cmd))
subprocess.run(cmd,check=True)
print(sha(exe))
sys.path.insert(0,str(repo/'tests'))
sys.argv=[__file__,str(cli),str(sdk)]
from cli_desktop_prefs import seed
with tempfile.TemporaryDirectory(dir=work) as tmp:
    base=Path(tmp)
    for key in ('HOME','CFFIXED_USER_HOME','XDG_CONFIG_HOME','TMPDIR','XDG_CACHE_HOME','XDG_DATA_HOME'):
        os.environ[key]=tmp
    root=seed(base)
    file=root/'settings.json'
    def check(case,expect):
        print(case,expect)
        subprocess.run([exe,root,'privacy',expect],check=True,timeout=12)
    if file.exists():file.unlink()
    check("missing","defaults")
    assert not file.exists()
    raw=b'{"general":{"defaultPermissionMode":"agent"}}'
    for mode,expect in [(0o644,"startup"),(0o640,"startup"),(0o620,"reject"),(0o600,"private")]:
        file.write_bytes(raw)
        file.chmod(mode)
        check(oct(mode),expect)
        assert file.read_bytes()==raw and file.stat().st_mode&0o777==mode
    for size,expect in [(65536,"private"),(65537,"reject")]:
        file.write_bytes(raw.ljust(size))
        check(size,expect)
        assert file.read_bytes()==raw.ljust(size)
    file.write_bytes(raw)
    link=base/'linked'
    os.link(file,link)
    check('hardlink','reject')
    file.unlink()
    file.symlink_to(link)
    check('symlink','reject')
    assert link.read_bytes()==raw and file.is_symlink()
    file.unlink()
    os.mkfifo(file,0o600)
    check('fifo','reject')
    file.unlink()
    slots=base/'slots'
    slots.mkdir()
    os.environ['Q23_SLOTS']=str(slots)
    subprocess.run([exe,root,'vault'],check=True,timeout=20)
    assert list(slots.iterdir())==[]
