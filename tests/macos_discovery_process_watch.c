/* Test-only dynamic interposer, never shipped or loaded by a helper. */
#include <spawn.h>
#include <unistd.h>
#include <sys/types.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
static unsigned starts;static const char *fault_path;static int fault_error;
void dc_test_path_fault(const char *p,int error){fault_path=p;fault_error=error;}
static char *watch_realpath(const char *p,char *out){if(fault_path&&!strcmp(fault_path,p)){errno=fault_error;return NULL;}return realpath(p,out);}
unsigned dc_test_process_starts(void){return starts;}
static int watch_spawn(pid_t *p,const char *path,const posix_spawn_file_actions_t *f,const posix_spawnattr_t *a,char *const v[],char *const e[]){starts++;return posix_spawn(p,path,f,a,v,e);}
static int watch_spawnp(pid_t *p,const char *path,const posix_spawn_file_actions_t *f,const posix_spawnattr_t *a,char *const v[],char *const e[]){starts++;return posix_spawnp(p,path,f,a,v,e);}
static pid_t watch_fork(void){starts++;return fork();}
static int watch_execve(const char *p,char *const a[],char *const e[]){starts++;return execve(p,a,e);}
__attribute__((used)) static struct {const void *replacement,*original;} interpose[] __attribute__((section("__DATA,__interpose")))={
 {(const void *)watch_realpath,(const void *)realpath},
 {(const void *)watch_spawn,(const void *)posix_spawn},{(const void *)watch_spawnp,(const void *)posix_spawnp},{(const void *)watch_fork,(const void *)fork},{(const void *)watch_execve,(const void *)execve}};
