/* Host-side fixed-program observer. Only called with a freshly checked plan;
 * no shell, PATH lookup, inherited model environment, or user executable. */
#include <spawn.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
static ah_status readonly_process(files *s,J *words,const ah_hooks *hooks,uint64_t start,unsigned timeout,readonly_bytes *bytes,const readonly_bytes *input,int sandbox_only){
 size_t n=json_object_array_length(words);if(!n||n>66)return AH_INVALID_ARGUMENTS;
 const char *program=probe_arg(words,0),*base=strrchr(program,'/');base=base?base+1:program;
 int version_fd=-1;
 struct stat original={0};
 char *argv[160]={0},mapped[66][48];int pinned[66],fds[2]={-1,-1},nullfd=-1;size_t held=0,used=0;int cwd=s->root;
 ah_status status=AH_READ_FAILED;posix_spawn_file_actions_t actions;int actions_ready=0;FILE *source=NULL;int pass[66],slot[66];size_t passing=0;int directories=0;
 argv[used++]=(char *)program;
 if(!strcmp(base,"ls"))argv[used++]="-P";
 if(!strcmp(base,"grep")){
  int recursive=0;for(size_t i=1;i<n;i++){const char *v=probe_arg(words,i);if(v[0]=='-'&&strchr(v,'r'))recursive=1;}
  if(recursive){
   const char *exclude[]={"--exclude=.env","--exclude=.env.*","--exclude=.netrc","--exclude=.npmrc","--exclude=.pypirc","--exclude=credentials.json","--exclude=secrets.json","--exclude=id_rsa","--exclude=id_dsa","--exclude=id_ecdsa","--exclude=id_ed25519","--exclude=*.pem","--exclude=*.key","--exclude=*.p12","--exclude=*.pfx","--exclude-dir=.ssh","--exclude-dir=.gnupg","--exclude-dir=.aws","--exclude-dir=.kube","--exclude-dir=.azure","--exclude-dir=.docker"};
   for(size_t i=0;i<sizeof exclude/sizeof *exclude;i++)argv[used++]=(char *)exclude[i];
  }
 }
 if(!strcmp(base,"git")){
  /* Repository config must not turn an observation into a pager, hook, external
   * diff or textconv invocation. No inherited Git configuration or SSH agent. */
  const char *safe[]={"--no-pager","--no-optional-locks","-c","core.fsmonitor=false","-c","core.hooksPath=/dev/null","-c","diff.external=","-c","core.pager=cat"};
  for(size_t i=0;i<sizeof safe/sizeof *safe;i++)argv[used++]=(char *)safe[i];
 }
 for(size_t i=1;i<n;i++){
  const char *v=probe_arg(words,i);
  if(v[0]=='/'){
   if(sandbox_only){
    size_t root_length=strlen(s->bound_read_path);
    if(strncmp(v,s->bound_read_path,root_length)||(v[root_length]&&v[root_length]!='/')){status=AH_DENIED;goto finish;}
    const char *relative=v+root_length;if(*relative=='/')relative++;if(!*relative)relative=".";
    int checked=dc_project_open_relative(s->root,relative,1);if(checked<0)checked=dc_project_open_relative(s->root,relative,0);
    if(checked<0){status=AH_DENIED;goto finish;}close(checked);
    argv[used++]=(char *)relative;continue;
   }
   int fd=readonly_open(s,v,1);if(fd<0)fd=readonly_open(s,v,0);if(fd<0)goto finish;
   pinned[held++]=fd;struct stat st;if(fstat(fd,&st))goto finish;
   /* 复用已逐级固定的描述符和这次实际读出的字节。仅对版本检查可接受的项目内
    * 普通文本启用，输出窗口与校验上限分开。不会二次按路径打开，或扩大授权范围。 */
   if(bytes->single_stage&&!input&&!strcmp(base,"cat")&&i+1==n&&
      (n==2||(n==3&&!strcmp(probe_arg(words,1),"--")))&&
      S_ISREG(st.st_mode)&&st.st_nlink==1&&st.st_size>=0&&st.st_size<=1048576){
    size_t root_len=strlen(s->bound_read_path);
    if(!strncmp(v,s->bound_read_path,root_len)&&v[root_len]=='/'&&path_ok(v+root_len+1,0)){
     size_t needed=(size_t)st.st_size;
     if(needed>bytes->capacity){
      char *expanded=realloc(bytes->data,needed+1);
      if(!expanded){status=AH_FAILED;goto finish;}
      bytes->data=expanded;bytes->capacity=needed;
     }
     version_fd=fd;original=st;
    }
   }
   if(S_ISDIR(st.st_mode)){
    if(cwd!=s->root)goto finish;cwd=fd;directories++;argv[used++]=".";
   }else if(!strcmp(base,"ls")){
    const char *slash=strrchr(v,'/');char parent_path[PATH_MAX];size_t prefix=(size_t)(slash-v);if(!prefix||prefix>=sizeof parent_path)goto finish;memcpy(parent_path,v,prefix);parent_path[prefix]=0;
    int parent_fd=readonly_open(s,parent_path,1);if(parent_fd<0)goto finish;pinned[held++]=parent_fd;cwd=parent_fd;argv[used++]=(char *)slash+1;
   }else{pass[passing]=fd;slot[passing++]=(int)i;argv[used++]=mapped[i];}
  }else argv[used++]=(char *)v;
 }
 if(!strcmp(base,"git")&&n>1&&(!strcmp(probe_arg(words,1),"diff")||!strcmp(probe_arg(words,1),"show")||!strcmp(probe_arg(words,1),"log"))){
  /* Insert before user revisions and -- paths. */
  size_t at=12;memmove(argv+at+2,argv+at,(used-at)*sizeof *argv);argv[at]="--no-ext-diff";argv[at+1]="--no-textconv";used+=2;
 }
 int tree=(!strcmp(base,"find")||!strcmp(base,"du"))&&(directories||passing==0);
 if(!strcmp(base,"grep")&&directories)tree=1;
 if(!strcmp(base,"git")||tree||sandbox_only){
  dc_project_probe_runner runner=sandbox_only?s->discovery_runner:s->probe_runner;
  /* 只返回固定阶段信息，不把助手原始输出或宿主路径传给模型。 */
  if(!runner){
   bytes->failure="Read observation runner unavailable. Check signed host and Dunlin Project Command helper.";
   status=AH_TOOL_UNAVAILABLE;goto finish;
  }
  uint64_t elapsed=ah_os_now_ms(NULL)-start;if(timeout&&elapsed>=timeout){status=AH_TIMEOUT;goto finish;}
  char actual_git[PATH_MAX],git_reason[256];
  if(!strcmp(base,"git")){
   if(!inventory_apple_clt_executable(actual_git,git_reason,sizeof git_reason,1)){
    bytes->failure="Read observation requires verified Apple Command Line Tools Git. Check installation, permissions and code signature.";
    status=AH_TOOL_UNAVAILABLE;goto finish;
   }
   argv[0]=actual_git;
  }
  char *raw=NULL;status=runner(s->probe_context,tree&&!sandbox_only?cwd:s->root,(const char *const *)argv,NULL,hooks,
    bytes->capacity,timeout?timeout-(unsigned)elapsed:30000,&raw);
  if(status==AH_TOOL_UNAVAILABLE)bytes->failure="Read observation helper unavailable during dispatch. Check the signed app and nested helper.";
  J *receipt=raw?dunlin_json_parse(raw,strlen(raw)):NULL;free(raw);const char *output=str(receipt,"output");J *code=get(receipt,"exit_code");
  if((status==AH_DONE||status==AH_EXEC_FAILED)&&output&&json_object_is_type(code,json_type_int)){
   readonly_append(bytes,output,strlen(output));bytes->snapshot=1;bytes->exit_code=json_object_get_int(code);bytes->truncated|=json_object_get_boolean(get(receipt,"outputLimitReached"));status=AH_DONE;
  }else if(status==AH_DONE)status=AH_READ_FAILED;
  if(status==AH_READ_FAILED)bytes->failure="Read observation helper did not return a verified snapshot result.";
  json_object_put(receipt);goto finish;
 }
 if(pipe(fds)||fcntl(fds[0],F_SETFD,FD_CLOEXEC)||fcntl(fds[1],F_SETFD,FD_CLOEXEC))goto finish;
 /* wc would otherwise report an internal /dev/fd number as the file name.
  * Feed the already pinned file on stdin, just like the pipeline variant. */
 if(!input&&!strcmp(base,"wc")&&passing==1){
  nullfd=dup(pass[0]);argv[--used]=NULL;passing=0;
 }
 else if(input){source=tmpfile();if(!source||fwrite(input->data,1,input->size,source)!=input->size||fflush(source)||fseek(source,0,SEEK_SET))goto finish;nullfd=dup(fileno(source));}
 else nullfd=open("/dev/null",O_RDONLY|O_CLOEXEC);if(nullfd<0||posix_spawn_file_actions_init(&actions))goto finish;actions_ready=1;
 if(posix_spawn_file_actions_addfchdir(&actions,cwd)||
    posix_spawn_file_actions_adddup2(&actions,nullfd,0)||posix_spawn_file_actions_adddup2(&actions,fds[1],1)||
    posix_spawn_file_actions_adddup2(&actions,fds[1],2)||posix_spawn_file_actions_addclose(&actions,fds[0]))goto finish;
 /* Duplicate to distinct child-only numbers; dup2(fd,fd) would retain
  * FD_CLOEXEC and leave /dev/fd unreadable at exec. Never reuse a source slot. */
 int highest=nullfd>fds[1]?nullfd:fds[1];if(fds[0]>highest)highest=fds[0];if(cwd>highest)highest=cwd;
 for(size_t i=0;i<held;i++)if(pinned[i]>highest)highest=pinned[i];
 for(size_t i=0;i<passing;i++){
  int target=highest+1+(int)i;
  snprintf(mapped[slot[i]],sizeof mapped[slot[i]],"/dev/fd/%d",target);
  if(posix_spawn_file_actions_adddup2(&actions,pass[i],target))goto finish;
 }
 char *env[]={"PATH=/usr/bin:/bin","HOME=/var/empty","LANG=C","LC_ALL=C","GIT_CONFIG_NOSYSTEM=1","GIT_CONFIG_SYSTEM=/dev/null","GIT_CONFIG_GLOBAL=/dev/null","GIT_TERMINAL_PROMPT=0","GIT_OPTIONAL_LOCKS=0",NULL};
 posix_spawnattr_t attr;if(posix_spawnattr_init(&attr))goto finish;
 posix_spawnattr_setflags(&attr,POSIX_SPAWN_SETPGROUP|POSIX_SPAWN_CLOEXEC_DEFAULT);posix_spawnattr_setpgroup(&attr,0);
 pid_t pid=-1;int spawned=posix_spawn(&pid,program,&actions,&attr,argv,env);posix_spawnattr_destroy(&attr);
 if(spawned){status=AH_TOOL_UNAVAILABLE;goto finish;}
 close(fds[1]);fds[1]=-1;status=AH_DONE;int done=0,reaped=0,code=0;
 if(fcntl(fds[0],F_SETFL,O_NONBLOCK)<0)status=AH_READ_FAILED;
 while(status==AH_DONE&&(!done||!reaped)){
  status=readonly_interrupted(hooks,start,timeout);if(status!=AH_DONE)break;
  struct pollfd p={done?-1:fds[0],POLLIN|POLLHUP,0};int ready=poll(&p,1,20);if(ready<0&&errno!=EINTR){status=AH_READ_FAILED;break;}
  if(!done){char block[8192];ssize_t got;
   while((got=read(fds[0],block,sizeof block))>0){readonly_append(bytes,block,(size_t)got);status=readonly_interrupted(hooks,start,timeout);if(status!=AH_DONE)break;}
   if(status!=AH_DONE)break;
   if(!got)done=1;else if(got<0&&errno!=EAGAIN&&errno!=EINTR){status=AH_READ_FAILED;break;}
  }
  if(!reaped){pid_t child=waitpid(pid,&code,WNOHANG);if(child==pid)reaped=1;else if(child<0&&errno!=EINTR){status=AH_READ_FAILED;break;}}
 }
 if(status!=AH_DONE)kill(-pid,SIGKILL);
 if(!reaped){pid_t child;do{child=waitpid(pid,&code,0);}while(child<0&&errno==EINTR);reaped=child==pid;}
 if(status==AH_DONE&&(!reaped||!WIFEXITED(code)))status=AH_READ_FAILED;
 if(status==AH_DONE){
  bytes->exit_code=WEXITSTATUS(code);
  if(version_fd>=0&&!bytes->exit_code&&!bytes->truncated&&bytes->size==(size_t)original.st_size){
   struct stat after;
   if(!fstat(version_fd,&after)&&after.st_nlink==1&&after.st_size==original.st_size&&
      after.st_mtimespec.tv_sec==original.st_mtimespec.tv_sec&&after.st_mtimespec.tv_nsec==original.st_mtimespec.tv_nsec&&
      after.st_ctimespec.tv_sec==original.st_ctimespec.tv_sec&&after.st_ctimespec.tv_nsec==original.st_ctimespec.tv_nsec&&
      !memchr(bytes->data,0,bytes->size)&&ah_utf8_text(bytes->data,bytes->size))
    dc_sha256(bytes->data,bytes->size,bytes->sha256);
  }
  if(!strcmp(base,"wc")&&used==2){size_t begin=strspn(bytes->data," \t");if(begin){memmove(bytes->data,bytes->data+begin,bytes->size-begin+1);bytes->size-=begin;}}
 }
finish:
 if(source)fclose(source);
 if(actions_ready)posix_spawn_file_actions_destroy(&actions);
 for(size_t i=0;i<held;i++)close(pinned[i]);if(nullfd>=0)close(nullfd);if(fds[0]>=0)close(fds[0]);if(fds[1]>=0)close(fds[1]);return status;
}
