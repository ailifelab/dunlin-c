#include "../dunlin-compact/platform/workspace_changes.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

static int directory(const char *name) {
    assert(!mkdir(name,0700));
    int fd=open(name,O_RDONLY|O_DIRECTORY);
    assert(fd>=0);
    return fd;
}

static void file(const char *name,off_t length) {
    int fd=open(name,O_WRONLY|O_CREAT|O_EXCL,0600);
    assert(fd>=0 && !ftruncate(fd,length) && !close(fd));
}

static int stop(void *ctx) { return ctx!=NULL; }

int main(void) {
    int src=directory("src"),base=directory("baseline"),stage=directory("stage");
    int peer=directory("src/peer");
    close(directory("src/sub"));
    file("src/sub/a",2);
    file("src/sub/b",3);
    file("src/sub/hidden",5);
    file("src/unrelated",85899345920LL);
    assert(!symlink("sub","src/link"));
    workspace_snapshot_limits l={.bytes=5,.depth=1,.entries=3};
    const char *paths[]={"sub/a","sub/b","sub/a",NULL};
    const char *bad[]={"../src",NULL};
    assert(workspace_snapshot_copy_inputs(src,base,NULL,0,&l,NULL)<0 && errno==EFBIG);
    assert(workspace_snapshot_copy_inputs(src,base,NULL,0,&l,bad)<0 && errno==EINVAL);
    bad[0]="peer";
    assert(workspace_snapshot_copy_inputs(src,base,&peer,1,&l,bad)<0 && errno==EACCES);
    bad[0]="link/a";
    assert(workspace_snapshot_copy_inputs(src,base,NULL,0,&l,bad)<0 && errno==ENOTSUP);
    bad[0]="missing";
    assert(workspace_snapshot_copy_inputs(src,base,NULL,0,&l,bad)<0 && errno==ENOENT);
    l.cancelled=stop;l.context=&l;
    assert(workspace_snapshot_copy_inputs(src,base,NULL,0,&l,paths)<0 && errno==ECANCELED);
    l.context=NULL;l.bytes=4;
    assert(workspace_snapshot_copy_inputs(src,base,NULL,0,&l,paths)<0 && errno==EFBIG);
    assert(access("baseline/sub",F_OK) && errno==ENOENT);
    l.bytes=5;
    assert(!workspace_snapshot_copy_inputs(src,base,NULL,0,&l,paths));
    assert(!access("baseline/sub/a",F_OK) && !access("baseline/sub/b",F_OK));
    assert(access("baseline/sub/hidden",F_OK) && access("baseline/unrelated",F_OK));
    assert(!workspace_snapshot_copy(base,stage,NULL,0,&l));
    file("stage/sub/hidden",1);
    workspace_change_plan plan;
    l.bytes=1024;l.entries=64;
    assert(workspace_plan_changes(base,stage,src,NULL,0,&l,&plan)<0 && errno==ESTALE && !plan.count);
    int empty=directory("empty");
    const char *none[]={NULL};
    assert(!workspace_snapshot_copy_inputs(src,empty,NULL,0,&l,none));
    assert(workspace_plan_changes(base,empty,src,NULL,0,&l,&plan)<0 && errno==ESTALE && !plan.count);
    const char *many[WORKSPACE_INPUT_COUNT+2]={0};
    for (size_t i=0;i<=WORKSPACE_INPUT_COUNT;i++) many[i]="sub/a";
    assert(workspace_snapshot_copy_inputs(src,empty,NULL,0,&l,many)<0 && errno==EINVAL);
    many[WORKSPACE_INPUT_COUNT]=NULL;
    assert(!workspace_snapshot_copy_inputs(src,empty,NULL,0,&l,many));
    assert(!access("empty/sub/a",F_OK) && access("empty/sub/b",F_OK));
    close(empty);
    close(src);close(base);close(stage);close(peer);
    puts("PASS selected siblings, aggregate budget, preflight, cancel, symlink, traversal, peer, missing, live collision, partial directory removal, empty selection, maximum count");
}
