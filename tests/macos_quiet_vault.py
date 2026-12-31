"""隔离运行 macOS 密钥库边界回归。安全框架常量只读，所有调用在编译时重命名并在启动前核对。"""
from pathlib import Path
import os,re,sys,subprocess,tempfile
assert __debug__ and sys.platform=='darwin'
root=Path(__file__).resolve().parents[1]
os.chdir(root)
replacements=dict(SecItemDelete='delete',SecItemCopyMatching='copy',SecItemAdd='add',
                  SecItemUpdate='update',SecTaskCreateFromSelf='task',
                  SecTaskCopyValueForEntitlement='entitlement',SecKeychainCopyDomainSearchList='list',
                  SecKeychainGetUserInteractionAllowed='get',SecKeychainSetUserInteractionAllowed='set')
flags=['-DDUNLIN_TEST_FAKE_SECURITY=1']+['-D%s=fixture_%s'%p for p in replacements.items()]
def run(*args,**kw):
    subprocess.run(args,check=True,timeout=45,**kw)
def audited(binary):
    names=subprocess.check_output(['/usr/bin/nm','-u',binary],text=True)
    blocked=re.findall(r'_(?:Sec\w+|.*LAContext)\b',names)
    if blocked:raise RuntimeError(('系统接口没有替换，禁止运行',blocked))
    print('PASS no system credential or LAContext imports',binary.name,flush=True)

def main():
    with tempfile.TemporaryDirectory(prefix='quiet-vault-') as temp:
        d=Path(temp)
        os.environ.update(HOME=temp,CFFIXED_USER_HOME=temp,TMPDIR=temp)
        clang=['xcrun','clang','-std=c11','-Wall','-Wextra','-Werror','-Iinclude',*flags]
        run(*clang,'-c','modules/native_vault_macos/vault.c','-o',d/'vault.o')
        run(*clang,'-c','modules/model_credentials/credentials.c','-o',d/'credentials.o')
        binary=d/'command'
        run(*clang,'-fobjc-arc','tests/macos_quiet_vault.m',d/'vault.o',d/'credentials.o',
            '-framework','Security','-framework','Foundation','-o',binary)
        audited(binary)
        run(binary)
        # 旧用例也替换搜索列表和交互开关。禁止一个未覆盖的调用逃逸到系统。
        stubs=d/'stubs.c'
        for case in ('vault_import','vault_delete_migrated','data_vault','vault_access_group'):
            src=root/('tests/macos_'+case+'.c')
            contents=src.read_text().replace('fixture_lookup','fixture_copy')
            copies=d/(case+'.c')
            copies.write_text(contents)
            hooks=[
                'OSStatus fixture_list(SecPreferencesDomain d,CFArrayRef*f){(void)d;const void *v=CFSTR("test");*f=CFArrayCreate(NULL,&v,1,&kCFTypeArrayCallBacks);return 0;}',
                'OSStatus fixture_get(Boolean *out){*out=ui;return 0;}',
                'OSStatus fixture_set(Boolean val){ui=val;return 0;}',
                'OSStatus fixture_add(CFDictionaryRef q,CFTypeRef*r){(void)q;(void)r;abort();}',
                'OSStatus fixture_update(CFDictionaryRef q,CFDictionaryRef r){(void)q;(void)r;abort();}',
                'OSStatus fixture_delete(CFDictionaryRef q){(void)q;abort();}',
                'OSStatus fixture_copy(CFDictionaryRef q,CFTypeRef*r){(void)q;(void)r;abort();}',
                'SecTaskRef fixture_task(CFAllocatorRef a){(void)a;abort();}',
                'CFTypeRef fixture_entitlement(SecTaskRef t,CFStringRef n,CFErrorRef*e){(void)t;(void)n;(void)e;abort();}']
            stubs.write_text('#include <Security/Security.h>\n#include <stdlib.h>\nstatic Boolean ui=1;\n' +
                             '\n'.join(x for x in hooks if x.split('(')[0].split()[-1]+'(' not in contents))
            binary=d/case
            run(*clang,copies,stubs,d/'vault.o','-framework','CoreFoundation','-framework','Security','-o',binary)
            audited(binary)
            run(binary)
if __name__=='__main__':main()
