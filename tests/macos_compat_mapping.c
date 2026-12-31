/* 此处只测内核给出的文件关系。签名检查和引擎恢复必须用真正的发行应用另行验证。 */
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../desktop/compatibility_mount_macos.inc"
int main(int argc,char **argv){
 assert(argc==4);
 const char *installed=argv[1],*mapped=argv[2],*synthetic=argv[3];
 char source[PATH_MAX];
 struct statfs fs;
 assert(!statfs(mapped,&fs));
 printf("Kernel %s flags 0x%x, source %s\n",fs.f_fstypename,fs.f_flags,fs.f_mntfromname);
 fflush(stdout);
 assert(!compat_mapped_source(installed,source));
 assert(!compat_mapped_source(synthetic,source));
 assert(!compat_mapped_pair(installed,installed,"/assets.json",0));
 assert(!compat_mapped_pair(mapped,synthetic,"/assets.json",0));
 assert(compat_mapped_source(mapped,source)&&!strcmp(source,installed));
 char extra[PATH_MAX];
 int n=snprintf(extra,sizeof extra,"%s/toolchain",mapped);
 assert(n>0&&(size_t)n<sizeof extra&&!compat_mapped_source(extra,source));
 puts("PASS actual mapping only. Plain directories, lookalike folders, duplicate data and other paths rejected.");
 return 0;
}
