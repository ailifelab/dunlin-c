#!/usr/bin/env python3
"""Exercise production Secret Service adapter with owned fixture values."""
from pathlib import Path
import subprocess,tempfile,hashlib,json,os
linux=Path(__file__).resolve().parents[1];project_root=linux.parents[1]
source=linux/'native_vault.c'
callbacks='#include "dunlin/native_vault_linux.h"\nstatic int vault_load(void *directory,const char *id,char **value){dc_linux_vault v={"org.dunlin.Copilot.Provider",directory,0};return dc_linux_vault_load(&v,id,value);}\nstatic int vault_save(void *directory,const char *id,const char *value){dc_linux_vault v={"org.dunlin.Copilot.Provider",directory,0};return dc_linux_vault_save(&v,id,value);}\n'
program='#define _GNU_SOURCE\n#include <libsecret/secret.h>\n#include <stdlib.h>\n#include <string.h>\n#include <assert.h>\n#include <unistd.h>\n#include <stdio.h>\n'+callbacks+r'''
int main(void){
 char directory[]="/tmp/dunlin-vault-owned-XXXXXX";assert(mkdtemp(directory));
 const char *key="deepseek-account-owned-validation",*fixture="owned-test-value";
 char *value=NULL;assert(vault_load(directory,key,&value)&&!value);
 assert(vault_save(directory,key,fixture));assert(vault_load(directory,key,&value));
 assert(value&&!strcmp(value,fixture));free(value);value=NULL;
 char other[256];snprintf(other,sizeof other,"%s/other",directory);
 assert(vault_load(other,key,&value)&&!value);
 assert(vault_save(directory,key,"owned-replacement"));assert(vault_load(directory,key,&value));
 assert(value&&!strcmp(value,"owned-replacement"));free(value);value=NULL;
 assert(vault_save(directory,key,NULL));assert(vault_load(directory,key,&value)&&!value);
 assert(vault_save(directory,key,NULL));assert(!rmdir(directory));
 puts("PASS actual production Secret Service callbacks: create/read/update/delete/idempotence and workspace credential isolation; owned fixture only");
}
'''
with tempfile.TemporaryDirectory(prefix='dunlin-vault-test-') as tmp:
 root=Path(tmp);c=root/'vault.c';c.write_text(program,encoding="utf-8");binary=root/'vault'
 flags=subprocess.check_output(['pkg-config','--cflags','--libs','libsecret-1'],universal_newlines=True).split()
 subprocess.run(['cc','-std=c11',*(['-O1','-g','-fsanitize=address','-fno-omit-frame-pointer'] if os.environ.get('DUNLIN_TEST_SANITIZE') else ['-O2']),'-Wall','-Wextra','-Werror=implicit-function-declaration','-Werror=int-conversion','-I'+str(project_root/'include'),str(c),str(source),*flags,'-o',str(binary)],check=True)
 subprocess.run([str(binary)],check=True)
 print('Production source sha256',hashlib.sha256(source.read_bytes()).hexdigest())
