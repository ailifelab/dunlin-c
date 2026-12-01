#ifndef DUNLIN_WRITE_SCOPE_H
#define DUNLIN_WRITE_SCOPE_H
/* Applied inside the child after fchdir, before dropping the workspace fd.
 * Rules are inherited across exec and fork. Fail closed on unsupported hosts. */
#ifdef __linux__
#include "linux_landlock_abi.h"
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include "linux_bwrap_scope.h"
/* Linux UAPI bit numbers are stable. Distribution headers may predate
 * ABI 2/3 even when the running kernel implements both rights. */
#ifndef LANDLOCK_ACCESS_FS_REFER
#define LANDLOCK_ACCESS_FS_REFER (1ULL << 13)
#endif
#ifndef LANDLOCK_ACCESS_FS_TRUNCATE
#define LANDLOCK_ACCESS_FS_TRUNCATE (1ULL << 14)
#endif
#if defined(SYS_landlock_create_ruleset) && defined(SYS_landlock_add_rule) && defined(SYS_landlock_restrict_self)
#if defined(__has_include)
#if __has_include(<linux/mount.h>)
#include <linux/mount.h>
#endif
#endif
#include "landlock_peers.h"
#endif
static int restrict_workspace_writes(int dir,const workspace_peers *peers) {
#if defined(SYS_landlock_create_ruleset) && defined(SYS_landlock_add_rule) && defined(SYS_landlock_restrict_self)
    struct stat root,work;
    if(stat("/",&root)||fstat(dir,&work)||(root.st_dev==work.st_dev && root.st_ino==work.st_ino))return -1;
    int abi=syscall(SYS_landlock_create_ruleset,NULL,0,LANDLOCK_CREATE_RULESET_VERSION);
#ifdef DUNLIN_FORCE_BWRAP_SCOPE
    (void)abi;return -2;
#endif
    if(abi<3)return -2;
    char workspace_path[PATH_MAX];
    if(workspace_fd_path(dir,workspace_path))return -1;
    /* Additive ancestor grants cannot exclude a live nested workspace while
     * preserving creation of unrelated files at the parent's top level.
     * Namespace read-only peer mounts express both without host privileges. */
    for(size_t i=0;i<peers->count;i++)
        if(workspace_below(peers->paths[i],workspace_path))return -2;
    int aliases=scope_has_write_aliases(dir,workspace_path);
    if(aliases<0)return -1;
    if(aliases)return -2;
    __u64 rights=LANDLOCK_ACCESS_FS_WRITE_FILE|LANDLOCK_ACCESS_FS_REMOVE_DIR|
        LANDLOCK_ACCESS_FS_REMOVE_FILE|LANDLOCK_ACCESS_FS_MAKE_DIR|LANDLOCK_ACCESS_FS_MAKE_REG|
        LANDLOCK_ACCESS_FS_MAKE_FIFO|LANDLOCK_ACCESS_FS_MAKE_SOCK|LANDLOCK_ACCESS_FS_MAKE_SYM|
        LANDLOCK_ACCESS_FS_MAKE_BLOCK|LANDLOCK_ACCESS_FS_MAKE_CHAR|LANDLOCK_ACCESS_FS_REFER|
        LANDLOCK_ACCESS_FS_TRUNCATE;
    struct landlock_ruleset_attr rules={.handled_access_fs=rights};
    int fd=syscall(SYS_landlock_create_ruleset,&rules,sizeof rules,0);
    if(fd<0)return -1;
    int rc=linux_workspace_rules(fd,dir,peers,rights);
    /* Compiler launchers redirect diagnostics here. Authorize only the
     * verified Linux null device, never the surrounding device directory. */
    if(!rc) {
        int nullfd=open("/dev/null",O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
        struct stat dev;
        if(nullfd<0 || fstat(nullfd,&dev) || !S_ISCHR(dev.st_mode) ||
           major(dev.st_rdev)!=1 || minor(dev.st_rdev)!=3) rc=-1;
        else {
            struct landlock_path_beneath_attr sink={
                .allowed_access=LANDLOCK_ACCESS_FS_WRITE_FILE,.parent_fd=nullfd};
            rc=syscall(SYS_landlock_add_rule,fd,LANDLOCK_RULE_PATH_BENEATH,&sink,0);
        }
        if(nullfd>=0)close(nullfd);
    }
    if(!rc)rc=prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0);
    if(!rc)rc=syscall(SYS_landlock_restrict_self,fd,0);
    close(fd);return rc;
#else
    (void)dir;(void)peers;return -2;
#endif
}
#define DUNLIN_HAVE_WRITE_SCOPE 1
#endif
#if !defined(__APPLE__) && !defined(DUNLIN_HAVE_WRITE_SCOPE)
static int restrict_workspace_writes(int dir,const workspace_peers *peers){(void)dir;(void)peers;return -1;}
#endif
#endif
