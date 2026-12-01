#ifndef DUNLIN_LINUX_BWRAP_SCOPE_H
#define DUNLIN_LINUX_BWRAP_SCOPE_H
/* Optional old-kernel filesystem-write backend. It is not a network sandbox.
 * Only trusted distro bwrap and the installed FD-closing bootstrap may run.
 * All namespace setup happens in this managed child, never in the embedding
 * process. No extra original-host directory descriptor reaches the command. */
#include <dirent.h>
#include <stdint.h>
#ifndef DUNLIN_SCOPE_EXEC
#define DUNLIN_SCOPE_EXEC "/usr/libexec/dunlin-scoped-exec"
#endif
#define DUNLIN_SCOPE_PINS 256
typedef struct {char *path;int fd,readonly;} scope_pin;
static int scope_below(const char *path,const char *parent){size_t n=strlen(parent);return !strncmp(path,parent,n)&&path[n]=='/';}
static int scope_trusted(const char *path){
 int fd=open(path,O_PATH|O_NOFOLLOW|O_CLOEXEC);struct stat st;
 if(fd>=0&&!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_uid==0&&st.st_nlink==1&&!(st.st_mode&022)&&(st.st_mode&0111))return fd;
 if(fd>=0)close(fd);
 return -1;
}
static int scope_mount_id(int fd,uint64_t *id){
 char path[64],line[256];snprintf(path,sizeof path,"/proc/self/fdinfo/%d",fd);FILE *file=fopen(path,"r");if(!file)return -1;int ok=0;
 while(fgets(line,sizeof line,file)){unsigned long long value;if(sscanf(line,"mnt_id: %llu",&value)==1){*id=(uint64_t)value;ok=1;break;}}
 fclose(file);return ok?0:-1;
}
static int scope_open_beneath(int root,const char *relative){
 int fd=fcntl(root,F_DUPFD_CLOEXEC,3);if(fd<0||!*relative)return fd;
 char path[PATH_MAX];if(strlen(relative)>=sizeof path){close(fd);return -1;}strcpy(path,relative);char *save=NULL,*part=strtok_r(path,"/",&save);
 while(part){if(!strcmp(part,".")||!strcmp(part,"..")){close(fd);return -1;}int next=openat(fd,part,O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);close(fd);if(next<0)return -1;fd=next;part=strtok_r(NULL,"/",&save);}return fd;
}
static int scope_add_pin(scope_pin *pins,size_t *count,int root,const char *root_path,const char *path,int readonly){
 for(size_t i=0;i<*count;i++)if(!strcmp(pins[i].path,path)){pins[i].readonly|=readonly;return 0;}
 if(*count>=DUNLIN_SCOPE_PINS)return -1;
 size_t length=strlen(root_path);if(strcmp(path,root_path)&&!scope_below(path,root_path))return -1;
 int fd=scope_open_beneath(root,path+length+(path[length]=='/'));if(fd<0)return -1;char *copy=strdup(path);if(!copy){close(fd);return -1;}pins[(*count)++]=(scope_pin){copy,fd,readonly};return 0;
}
static int scope_scan(int dir,const char *path,scope_pin *pins,size_t *count,uint64_t mount_id,size_t *nodes,unsigned depth){
 for(size_t i=0;i<*count;i++)if(pins[i].readonly&&!strcmp(pins[i].path,path))return 0;
 if(depth>64||++*nodes>200000)return -1;
 uint64_t actual;if(scope_mount_id(dir,&actual)||actual!=mount_id)return -1;
 int fd=openat(dir,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);DIR *stream=fd<0?NULL:fdopendir(fd);if(!stream){if(fd>=0)close(fd);
 return -1;}
 int rc=0;while(!rc){errno=0;struct dirent *entry=readdir(stream);if(!entry){rc=errno?-1:0;break;}if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,".."))continue;
  if(++*nodes>200000){rc=-1;break;}int child=openat(dir,entry->d_name,O_PATH|O_NOFOLLOW|O_CLOEXEC);struct stat st;uint64_t child_mount;
  if(child<0||fstat(child,&st)){if(child>=0)close(child);rc=-1;break;}
  char sub[PATH_MAX];if(snprintf(sub,sizeof sub,"%s/%s",path,entry->d_name)>=(int)sizeof sub){close(child);rc=-1;break;}
  int protected=0;for(size_t i=0;i<*count;i++)if(pins[i].readonly&&!strcmp(pins[i].path,sub))protected=1;
  if(!protected&&(scope_mount_id(child,&child_mount)||child_mount!=mount_id))rc=-1;
  if(!rc&&!protected&&S_ISREG(st.st_mode)&&st.st_nlink!=1){
   if(*count>=DUNLIN_SCOPE_PINS)rc=-1;
   else{int held=fcntl(child,F_DUPFD_CLOEXEC,3);char *copy=strdup(sub);if(held<0||!copy){if(held>=0)close(held);free(copy);rc=-1;}else pins[(*count)++]=(scope_pin){copy,held,1};}
  }
  if(!rc&&!protected&&S_ISDIR(st.st_mode))rc=scope_scan(child,sub,pins,count,mount_id,nodes,depth+1);
  close(child);
 }
 closedir(stream);return rc;
}
static int scope_pin_compare(const void *a,const void *b){const scope_pin *x=a,*y=b;size_t n=strlen(x->path),m=strlen(y->path);return n<m?-1:n>m?1:strcmp(x->path,y->path);}
/* Landlock ancestor grants also authorize pre-existing hardlink aliases.
 * Its additive rules cannot subtract those inodes. Route such a tree through
 * the namespace backend instead of granting it wholesale. A failed bounded
 * metadata walk must never be interpreted as an alias-free workspace. */
static int scope_has_write_aliases(int root,const char *path){
 scope_pin pins[DUNLIN_SCOPE_PINS]={0};size_t count=0,nodes=0;uint64_t mount_id;
 int rc=scope_mount_id(root,&mount_id);
 if(!rc)rc=scope_scan(root,path,pins,&count,mount_id,&nodes,0);
 int aliases=count!=0;
 for(size_t i=0;i<count;i++){close(pins[i].fd);free(pins[i].path);}
 return rc?-1:aliases;
}
/* Some compatibility layers cannot exec an ELF through an FD. Path execution
 * still requires the same pinned inode and a root-owned, non-writable directory
 * chain. An unprivileged peer cannot replace any component between check/exec. */
static int scope_same_trusted_bwrap(int executable){
 const char *components[]={"usr","bin"};
 int dir=open("/",O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);struct stat st,pinned,current;
 if(dir<0)return 0;
 for(size_t i=0;i<3;i++){
  if(fstat(dir,&st)||st.st_uid!=0||(st.st_mode&022)){close(dir);return 0;}
  if(i<2){int next=openat(dir,components[i],O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);close(dir);if(next<0)return 0;dir=next;}
 }
 int fd=openat(dir,"bwrap",O_PATH|O_NOFOLLOW|O_CLOEXEC);close(dir);
 int same=fd>=0&&!fstat(fd,&current)&&!fstat(executable,&pinned)&&
  S_ISREG(current.st_mode)&&current.st_uid==0&&!(current.st_mode&022)&&
  current.st_dev==pinned.st_dev&&current.st_ino==pinned.st_ino;
 if(fd>=0)close(fd);
 return same;
}
static _Noreturn void linux_bwrap_exec(int root,const workspace_peers *peers,const char *exe,char *const original[],char *const env[]){
 scope_pin pins[DUNLIN_SCOPE_PINS]={0};size_t count=0;char path[PATH_MAX];int bwrap=scope_trusted("/usr/bin/bwrap"),bootstrap=scope_trusted(DUNLIN_SCOPE_EXEC);
 if(!exe||!original||!original[0]||strcmp(exe,original[0])||bwrap<0||bootstrap<0||workspace_fd_path(root,path)||!strcmp(path,"/")||scope_add_pin(pins,&count,root,path,path,0))goto fail;
 /* The outermost protected descendant covers its children. Ancestor bind
  * mountpoints prevent renaming a container directory around a protected peer. */
 for(size_t i=0;i<peers->count;i++){
  const char *peer=peers->paths[i];if(!scope_below(peer,path))continue;int covered=0;for(size_t j=0;j<peers->count;j++)if(i!=j&&scope_below(peer,peers->paths[j])&&scope_below(peers->paths[j],path))covered=1;if(covered)continue;
  char ancestor[PATH_MAX];if(strlen(peer)>=sizeof ancestor)goto fail;strcpy(ancestor,peer);
  for(char *p=ancestor+strlen(path)+1;(p=strchr(p,'/'));p++){*p=0;int rc=scope_add_pin(pins,&count,root,path,ancestor,0);*p='/';if(rc)goto fail;}
  if(scope_add_pin(pins,&count,root,path,peer,1))goto fail;
 }
 uint64_t mount_id;size_t nodes=0;if(scope_mount_id(root,&mount_id)||scope_scan(root,path,pins,&count,mount_id,&nodes,0))goto fail;qsort(pins,count,sizeof *pins,scope_pin_compare);
 size_t argc=0;while(original[argc])if(++argc>256)goto fail;
 char **args=calloc(32+count*3+argc,sizeof *args);if(!args)goto fail;
 char descriptors[DUNLIN_SCOPE_PINS][64];size_t n=0;
 args[n++]="/usr/bin/bwrap";args[n++]="--unshare-user";args[n++]="--unshare-pid";args[n++]="--unshare-ipc";args[n++]="--unshare-uts";args[n++]="--die-with-parent";args[n++]="--new-session";args[n++]="--ro-bind";args[n++]="/";args[n++]="/";
 for(size_t i=0;i<count;i++){snprintf(descriptors[i],sizeof descriptors[i],"/proc/self/fd/%zu",i+3);args[n++]=pins[i].readonly?"--ro-bind":"--bind";args[n++]=descriptors[i];args[n++]=pins[i].path;}
 args[n++]="--proc";args[n++]="/proc";args[n++]="--dev";args[n++]="/dev";args[n++]="--chdir";args[n++]=path;args[n++]=(char*)DUNLIN_SCOPE_EXEC;for(size_t i=0;i<argc;i++)args[n++]=original[i];args[n]=NULL;
 /* Duplicate above the destination range first, avoiding descriptor cycles.
  * The helper binary FD remains CLOEXEC; setup directory FDs do not. */
 int held[DUNLIN_SCOPE_PINS];for(size_t i=0;i<count;i++){held[i]=fcntl(pins[i].fd,F_DUPFD_CLOEXEC,(int)count+4);if(held[i]<0)goto fail;}
 int executable=fcntl(bwrap,F_DUPFD_CLOEXEC,(int)count+4);if(executable<0)goto fail;
 for(size_t i=0;i<count;i++)if(dup2(held[i],(int)i+3)<0||fcntl((int)i+3,F_SETFD,0))goto fail;
 if(dup2(executable,(int)count+3)<0||fcntl((int)count+3,F_SETFD,FD_CLOEXEC))goto fail;
 close_from((int)count+4);
 /* Bootstrap path is immutable to this uid and read-only in the new root.
  * bwrap closes extra fds in namespace init; bootstrap closes them in command. */
 fexecve((int)count+3,args,env);
 if((errno==ENOENT||errno==ENOSYS)&&scope_same_trusted_bwrap((int)count+3))execve("/usr/bin/bwrap",args,env);
fail:;
 static const char why[]="Forbidden: trusted namespace write isolation unavailable (helper, namespace, alias or resource limit)\n";
 ssize_t written=write(2,why,sizeof why-1);(void)written;_exit(126);
}
#endif
