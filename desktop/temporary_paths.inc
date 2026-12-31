/* Included by project_files.c to share the bounded file reader and writer. */
typedef enum { TEMP_FILE_READ, TEMP_FILE_WRITE, TEMP_DIRECTORY_WRITE, TEMP_DIRECTORY_LIST } temporary_scope;
typedef struct temporary_grant {
 struct temporary_grant *next;
 temporary_path_run *task;
 temporary_scope scope;
 int denied;
 dev_t device;
 ino_t inode;
 char chat[65];
 char path[];
} temporary_grant;

struct dc_temporary_paths {
 _Atomic unsigned refs;
 pthread_mutex_t lock;
 temporary_grant *grants;
 temporary_path_run *runs;
};
struct temporary_path_run {
 dc_temporary_paths *registry;
 temporary_path_run *next;
 int revoked;
 int (*review)(void *,const char *,const char *);
 void *user;
 char chat[65];
 char home[PATH_MAX],output[PATH_MAX],data[PATH_MAX];
};

dc_temporary_paths *dc_temporary_paths_open(void){
 dc_temporary_paths *paths=calloc(1,sizeof *paths);
 if(!paths)return NULL;
 if(pthread_mutex_init(&paths->lock,NULL)){free(paths);return NULL;}
 atomic_init(&paths->refs,1);
 return paths;
}
dc_temporary_paths *dc_temporary_paths_retain(dc_temporary_paths *paths){
 if(paths)atomic_fetch_add(&paths->refs,1);
 return paths;
}
void dc_temporary_paths_close(dc_temporary_paths *paths){
 if(!paths||atomic_fetch_sub(&paths->refs,1)!=1)return;
 while(paths->grants){temporary_grant *grant=paths->grants;paths->grants=grant->next;free(grant);}
 pthread_mutex_destroy(&paths->lock);
 free(paths);
}
int dc_temporary_paths_revoke(dc_temporary_paths *paths,const char *chat){
 if(!paths||!chat)return 0;
 pthread_mutex_lock(&paths->lock);
 for(temporary_path_run *run=paths->runs;run;run=run->next)
  if(!strcmp(run->chat,chat))run->revoked=1;
 for(temporary_grant **link=&paths->grants;*link;){
  temporary_grant *grant=*link;
  if(strcmp(grant->chat,chat)){link=&grant->next;continue;}
  *link=grant->next;
  free(grant);
 }
 pthread_mutex_unlock(&paths->lock);
 return 1;
}
static void temporary_run_close(temporary_path_run *run){
 if(!run)return;
 dc_temporary_paths *paths=run->registry;
 pthread_mutex_lock(&paths->lock);
 for(temporary_grant **link=&paths->grants;*link;){
  temporary_grant *grant=*link;
  if(grant->task!=run){link=&grant->next;continue;}
  *link=grant->next;
  free(grant);
 }
 temporary_path_run **link=&paths->runs;
 while(*link!=run)link=&(*link)->next;
 *link=run->next;
 pthread_mutex_unlock(&paths->lock);
 free(run);
}

/* Walk from a pinned descriptor. Disallow mount transitions below an approved
 * directory, and always refuse symlinks, including the final directory. */
static int temporary_directory(int anchor,const char *relative,int create,int confined){
 int fd=openat(anchor,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
 if(fd<0||!*relative)return fd;
 struct stat root;
 if(confined&&fstat(fd,&root)){close(fd);return -1;}
 char path[PATH_MAX];snprintf(path,sizeof path,"%s",relative);
 for(char *part=path,*next;part;part=next){
  next=strchr(part,'/');
  if(next)*next++=0;
  int child=openat(fd,part,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
  if(child<0&&create&&errno==ENOENT&&(!mkdirat(fd,part,0700)||errno==EEXIST))
   child=openat(fd,part,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
  int failure=errno;
  close(fd);
  if(child<0){errno=failure;return -1;}
  struct stat st;
  if((confined||create)&&(fstat(child,&st)||(confined&&st.st_dev!=root.st_dev)||
     (create&&(st.st_uid!=geteuid()||(st.st_mode&022))))){
   close(child);errno=EPERM;return -1;
  }
  fd=child;
 }
 return fd;
}
static int temporary_absolute_directory(const char *path){
 int root=open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
 if(root<0)return -1;
 int fd=temporary_directory(root,path+1,0,0);
 int failure=errno;close(root);errno=failure;
 return fd;
}
static int temporary_contains(const char *root,const char *path){
 size_t n=strlen(root);
 return n&&(!strcmp(root,"/")||(!strncmp(root,path,n)&&(!path[n]||path[n]=='/')));
}
static int temporary_safe_external(const temporary_path_run *run,const char *path,int directory){
 return path_ok(path+1,0)&&!credential_path(path+1)&&
     !temporary_contains(run->data,path)&&
     (!directory||(*run->home&&strchr(path+1,'/')&&!temporary_contains(path,run->home)&&
                   !temporary_contains(path,run->data)));
}
static int temporary_home(char home[PATH_MAX]){
 const char *path=getenv("HOME");
 char buffer[16384];
 struct passwd pw,*entry=NULL;
 if(!path||!*path){
  if(getpwuid_r(geteuid(),&pw,buffer,sizeof buffer,&entry)||!entry)return 0;
  path=entry->pw_dir;
 }
 if(*path!='/'||!path_ok(path+1,0))return 0;
 snprintf(home,PATH_MAX,"%s",path);
 return 1;
}
static int temporary_default(temporary_path_run *run,int create){
 if(!*run->output)return -1;
 int home=temporary_absolute_directory(run->home);
 if(home<0)return -1;
 int fd=temporary_directory(home,run->output+strlen(run->home)+1,create,1);
 close(home);
 if(fd>=0){
  struct stat st;
  if(fstat(fd,&st)||st.st_uid!=geteuid()||(st.st_mode&077)){close(fd);return -1;}
 }
 return fd;
}
#ifdef __APPLE__
const char *dc_project_default_path(const ah_tool_service *tools){
 files *s=tools?tools->ctx:NULL;
 return s&&s->temporary&&*s->temporary->output?s->temporary->output:NULL;
}
int dc_project_default_open(const ah_tool_service *tools){
 files *s=tools?tools->ctx:NULL;
 return s&&s->temporary?temporary_default(s->temporary,1):-1;
}
#endif
static J *temporary_schema(files *s,J *a){
 static const char *const definitions[]={
  "{\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"description\":\"Read UTF-8 text. Use a relative path for this chat’s default workspace or the exact absolute file requested by the user for external reading. External access requires trusted approval. Use nextOffset with the same path to continue a truncated page.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"offset\":{\"type\":\"integer\"},\"max_bytes\":{\"type\":\"integer\"}},\"required\":[\"path\"],\"additionalProperties\":false}}}",
  "{\"type\":\"function\",\"function\":{\"name\":\"write_file\",\"description\":\"Write a UTF-8 file. For a new output use a relative filename in this chat’s default workspace. Use an absolute path only for the external file the user requested. Include expected_sha256 from read_file for existing files, or new to create. External access requires trusted approval.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"text\":{\"type\":\"string\"},\"expected_sha256\":{\"type\":\"string\"}},\"required\":[\"path\",\"text\",\"expected_sha256\"],\"additionalProperties\":false}}}",
  "{\"type\":\"function\",\"function\":{\"name\":\"list_files\",\"description\":\"List files under a previously approved directory (absolute path), or the default workspace (relative path or empty root). Entries are relative to the listed directory. Use nextAfter as after for another page. Listing cannot grant access.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"after\":{\"type\":\"string\"},\"limit\":{\"type\":\"integer\"}},\"required\":[\"path\"],\"additionalProperties\":false}}}",
  "{\"type\":\"function\",\"function\":{\"name\":\"request_directory_access\",\"description\":\"Request read/write access to the named external directory only when the user explicitly wants to modify files within that directory. Use absolute file paths within the approved directory for subsequent reads and writes. For a single named file, use read_file or write_file directly.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}},\"required\":[\"path\"],\"additionalProperties\":false}}}"
 };
 size_t count=sizeof definitions/sizeof *definitions;
 for(size_t i=0;i<count;i++){
  if(s->mode==1&&(i==1||i==3))continue;
  J *entry=json_tokener_parse(definitions[i]);
#ifdef __APPLE__
  if(entry&&*s->temporary->output&&i<3){
   const char *purpose[]={"Read UTF-8 text. Continue with nextOffset and the same path.",
       "Write UTF-8 text with expected_sha256 from read_file or new for creation.",
       "List a directory. Continue with nextAfter as after."};
   char desc[PATH_MAX+300];
   snprintf(desc,sizeof desc,"%s Use absolute paths. Default workspace: %s. External paths need explicit user scope and approval.",purpose[i],s->temporary->output);
   json_object_object_add(get(entry,"function"),"description",json_object_new_string(desc));
  }
#endif
  if(!entry||json_object_array_add(a,entry)){json_object_put(entry);json_object_put(a);return NULL;}
 }
 return a;
}
static ah_status temporary_check(files *s,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){
 int read=!strcmp(name,"read_file"),write=!strcmp(name,"write_file");
 int directory=!strcmp(name,"request_directory_access"),list=!strcmp(name,"list_files");
 if((!read&&!write&&!directory&&!list)||(s->mode&&!read&&!list)){
  snprintf(error,cap,"Only scoped file operations are available in this chat. Shell and subprocesses are disabled.");
  return AH_TOOL_UNAVAILABLE;
 }
 const char *path=str(args,"path");
 if(!path||!json_object_is_type(args,json_type_object))goto invalid;
 if(*path=='/'){
  if(!temporary_safe_external(s->temporary,path,directory)||
     (!directory&&!list&&!strcmp(path,s->temporary->output)))goto invalid;
 }else if(directory||!path_ok(path,list)||credential_path(path))goto invalid;
 if(read){
  json_object_object_foreach(args,key,value){
   if(!strcmp(key,"path"))continue;
   int offset=!strcmp(key,"offset"),maximum=!strcmp(key,"max_bytes");
   if((!offset&&!maximum)||!json_object_is_type(value,json_type_int)||
      json_object_get_int64(value)<maximum||json_object_get_uint64(value)>1048576)goto invalid;
  }
 }else if(list){
  json_object_object_foreach(args,key,value){
   if(!strcmp(key,"path"))continue;
   if(!strcmp(key,"after")){
    const char *after=str(args,"after");
    if(!path_ok(after,1)||strchr(after,'/'))goto invalid;
   }else if(strcmp(key,"limit")||!json_object_is_type(value,json_type_int)||
            json_object_get_int64(value)<1||json_object_get_uint64(value)>LIST_PAGE_LIMIT)goto invalid;
  }
 }else if(write){
  const char *text=str(args,"text"),*hash=str(args,"expected_sha256");
  if(json_object_object_length(args)!=3||!text||strlen(text)>1048576||!ah_utf8_text(text,strlen(text))||
     !hash||(strcmp(hash,"new")&&(strlen(hash)!=64||strspn(hash,"0123456789abcdef")!=64)))goto invalid;
 }else if(json_object_object_length(args)!=1)goto invalid;
 /* Compact checkpoints effects before calling. The route itself reviews and
  * enforces the path grant, including when called outside the Agent Loop. */
 *approval=0;*effect=write||directory;
 return AH_DONE;
invalid:
 snprintf(error,cap,"Expected a literal safe path and valid file arguments. Dot components, symlinks and broad directory access are prohibited.");
 return AH_INVALID_ARGUMENTS;
}
static temporary_grant *temporary_find(temporary_path_run *run,const char *path,temporary_scope scope){
 temporary_grant *match=NULL;
 for(temporary_grant *g=run->registry->grants;g;g=g->next){
  if(strcmp(g->chat,run->chat)||(g->task&&g->task!=run))continue;
  if(g->scope==scope&&!strcmp(g->path,path)){
   if(g->denied)return g;
   match=g;
  }else if(!match&&!g->denied&&
           ((scope==TEMP_FILE_READ&&g->scope==TEMP_FILE_WRITE&&!strcmp(g->path,path))||
            (scope!=TEMP_DIRECTORY_WRITE&&g->scope==TEMP_DIRECTORY_WRITE&&
             temporary_contains(g->path,path)&&(scope==TEMP_DIRECTORY_LIST||strcmp(g->path,path)))))match=g;
 }
 return match;
}
static int temporary_anchor(const char *path,int directory,char base[NAME_MAX+1],struct stat *st){
 char anchor[PATH_MAX];snprintf(anchor,sizeof anchor,"%s",path);
 if(!directory){
  char *last=strrchr(anchor,'/');
  snprintf(base,NAME_MAX+1,"%s",last+1);
  if(last==anchor)last++;
  *last=0;
 }
 int fd=temporary_absolute_directory(anchor);
 if(fd<0)return -1;
 if(fstat(fd,st)){close(fd);return -1;}
 if(directory){
  struct stat parent;
  int up=openat(fd,"..",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
  int allowed=up>=0&&!fstat(up,&parent)&&parent.st_dev==st->st_dev&&parent.st_ino!=st->st_ino;
  if(up>=0)close(up);
  if(!allowed){close(fd);return -1;}
 }
 return fd;
}
static int temporary_ancestor(int fd,const struct stat *wanted){
 int current=openat(fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
 while(current>=0){
  struct stat at,above;
  int up=openat(current,"..",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
  int valid=up>=0&&!fstat(current,&at)&&!fstat(up,&above);
  close(current);
  if(!valid){if(up>=0)close(up);return -1;}
  int found=at.st_dev==wanted->st_dev&&at.st_ino==wanted->st_ino;
  if(found||(at.st_dev==above.st_dev&&at.st_ino==above.st_ino)){close(up);return found;}
  current=up;
 }
 return -1;
}
static int temporary_anchor_allowed(temporary_path_run *run,int fd,const struct stat *identity,int directory){
 struct stat data;
 if(stat(run->data,&data)||temporary_ancestor(fd,&data)!=0)return 0;
 if(!directory)return 1;
 int data_fd=temporary_absolute_directory(run->data);
 int home_fd=temporary_absolute_directory(run->home);
 int ok=data_fd>=0&&home_fd>=0&&temporary_ancestor(data_fd,identity)==0&&temporary_ancestor(home_fd,identity)==0;
 if(data_fd>=0)close(data_fd);
 if(home_fd>=0)close(home_fd);
 return ok;
}
static int temporary_target_allowed(int parent_fd,const char *base,temporary_scope scope,const struct stat *anchor){
 struct stat target;
 if(fstatat(parent_fd,base,&target,AT_SYMLINK_NOFOLLOW))
  return errno==ENOENT&&scope==TEMP_FILE_WRITE;
 return S_ISREG(target.st_mode)&&target.st_nlink==1&&target.st_dev==anchor->st_dev;
}
static int temporary_review(temporary_path_run *run,const char *path,temporary_scope scope){
 if(!run->review)return 0;
 J *request=json_object_new_object();
 if(!request)return 0;
 json_object_object_add(request,"path",json_object_new_string(path));
 json_object_object_add(request,"scope",json_object_new_string(scope==TEMP_DIRECTORY_WRITE?"directory": "file"));
 json_object_object_add(request,"access",json_object_new_string(scope==TEMP_FILE_READ?"read":"readWrite"));
 int choice=run->review(run->user,"temporary_path_access",
     json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE));
 json_object_put(request);
 return choice==1||choice==2?choice:0;
}
static ah_status temporary_file(int dir,const char *base,const char *path,const char *name,J *args,
                                const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 if(!strcmp(name,"read_file")){
  read_failure failure;
  char *text=read_at_status(dir,base,1048576,NULL,&failure);
  if(!text)return result(out,failure==READ_TOO_LARGE?AH_BUDGET:AH_READ_FAILED,
      "Unable to read a bounded UTF-8 regular file at the approved path.");
  return encode_file_page(path,text,(size_t)json_object_get_int64(get(args,"offset")),
            (size_t)json_object_get_int64(get(args,"max_bytes")),cap,out);
 }
 J *mapped=json_object_new_object();
 if(!mapped)return AH_FAILED;
 const char *keys[]={"text","expected_sha256"};
 for(size_t i=0;i<sizeof keys/sizeof *keys;i++)json_object_object_add(mapped,keys[i],json_object_get(get(args,keys[i])));
 json_object_object_add(mapped,"path",json_object_new_string(base));
 /* Project journal entries can only be restored relative to a bound project.
  * Compact still records pending and final tool receipts for these writes. */
 files target={.root=dir};
 ah_status status=file_write(&target,name,mapped,hooks,timeout,out);
 json_object_put(mapped);
 if((status==AH_DONE||status==AH_UNKNOWN)&&*out){
  J *receipt=dunlin_json_parse(*out,strlen(*out));
  if(receipt){
   json_object_object_add(receipt,"path",json_object_new_string(path));
   char *encoded=strdup(json_object_to_json_string_ext(receipt,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE));
   if(encoded){free(*out);*out=encoded;}
   json_object_put(receipt);
  }
 }
 return status;
}
static ah_status temporary_list(int fd,J *args,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 if(fd<0)return result(out,AH_READ_FAILED,"Directory is unavailable within the approved scope.");
 J *mapped=json_object_new_object();
 if(!mapped){close(fd);return AH_FAILED;}
 files target={.root=fd,.protect_credentials=1};
 json_object_object_add(mapped,"path",json_object_new_string(""));
 const char *keys[]={"after","limit"};
 for(size_t i=0;i<sizeof keys/sizeof *keys;i++){
  J *value=get(args,keys[i]);
  if(value)json_object_object_add(mapped,keys[i],json_object_get(value));
 }
 ah_status status=file_list_page(&target,mapped,hooks,cap,timeout,out);
 json_object_put(mapped);
 close(fd);
 return status;
}
static ah_status temporary_default_call(files *s,const char *name,const char *path,J *args,
                                       const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 int writing=!strcmp(name,"write_file");
 int root=temporary_default(s->temporary,writing);
 if(root<0)return result(out,writing?AH_FAILED:AH_READ_FAILED,"Default workspace is absent or inaccessible.");
 if(!strcmp(name,"list_files")){
  int folder=temporary_directory(root,path,0,1);
  close(root);
  return temporary_list(folder,args,hooks,cap,timeout,out);
 }
 char parent_path[PATH_MAX],base[NAME_MAX+1],display[PATH_MAX];
 snprintf(parent_path,sizeof parent_path,"%s",path);
 char *last=strrchr(parent_path,'/');
 snprintf(base,sizeof base,"%s",last?last+1:parent_path);
 if(last)*last=0;else *parent_path=0;
 int n=snprintf(display,sizeof display,"%s/%s",s->temporary->output,path);
 int dir=temporary_directory(root,parent_path,0,1);
 close(root);
 struct stat st;
 if(dir<0||n<0||(size_t)n>=sizeof display||fstat(dir,&st)||
    !temporary_target_allowed(dir,base,writing?TEMP_FILE_WRITE:TEMP_FILE_READ,&st)){
  if(dir>=0)close(dir);
  return result(out,writing?AH_DENIED:AH_READ_FAILED,"Unsafe or inaccessible default-workspace path.");
 }
 /* Return a relative path so a paginated read remains in the same workspace. */
 ah_status status=temporary_file(dir,base,writing?display:path,name,args,hooks,cap,timeout,out);
 close(dir);
 return status;
}
#ifdef __APPLE__
/* 确认已有读写范围内的目录时只查现状，不创建目录或派生授权。调用方仍持有根描述符。 */
static int temporary_covered_directory(int root,const char *base,const char *path){
 if(root<0||!temporary_contains(base,path))return 0;
 const char *relative=path+strlen(base);
 int child=temporary_directory(root,*relative?relative+1:relative,0,1);
 if(child<0)return 0;
 close(child);
 return 1;
}
#endif
static ah_status temporary_call(files *s,const char *name,J *args,const ah_hooks *hooks,
                                size_t cap,unsigned timeout,char **out){
 temporary_path_run *run=s->temporary;
 dc_temporary_paths *paths=run->registry;
 const char *path=str(args,"path");
 temporary_scope scope=!strcmp(name,"read_file")?TEMP_FILE_READ:
     !strcmp(name,"write_file")?TEMP_FILE_WRITE:
     !strcmp(name,"list_files")?TEMP_DIRECTORY_LIST:TEMP_DIRECTORY_WRITE;
 if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return result(out,AH_CANCELLED,"cancelled");
 if(*path!='/')return temporary_default_call(s,name,path,args,hooks,cap,timeout,out);
 if(temporary_contains(run->output,path)&&scope!=TEMP_DIRECTORY_WRITE){
  const char *relative=path+strlen(run->output);
  return temporary_default_call(s,name,*relative?relative+1:relative,args,hooks,cap,timeout,out);
 }
 ah_status status=scope==TEMP_FILE_READ||scope==TEMP_DIRECTORY_LIST?AH_READ_FAILED:AH_DENIED;
 const char *failure="External access denied or revoked.";
 pthread_mutex_lock(&paths->lock);
 if(run->revoked)goto denied;
 temporary_grant *grant=temporary_find(run,path,scope);
 if((grant&&grant->denied)||(!grant&&scope==TEMP_DIRECTORY_LIST))goto denied;
#ifdef __APPLE__
 if(!grant&&scope==TEMP_DIRECTORY_WRITE){
  if(temporary_contains(run->output,path)){
   int root=temporary_default(run,0);
   int covered=temporary_covered_directory(root,run->output,path);
   if(root>=0)close(root);
   if(!covered)goto denied;
   pthread_mutex_unlock(&paths->lock);
   return result(out,AH_DONE,"This directory is already in the default workspace.");
  }
  /* 列目录和读写文件已覆盖下级目录。复用时仍按原授权锚点校验身份和有效期。 */
  temporary_grant *parent=temporary_find(run,path,TEMP_DIRECTORY_LIST);
  if(parent&&!parent->denied&&parent->scope==TEMP_DIRECTORY_WRITE)grant=parent;
 }
#endif
 char base[NAME_MAX+1];
 struct stat identity;
 if(!grant){
  int directory=scope==TEMP_DIRECTORY_WRITE;
  int fd=temporary_anchor(path,directory,base,&identity);
  if(fd<0||!temporary_anchor_allowed(run,fd,&identity,directory)||
     (!directory&&!temporary_target_allowed(fd,base,scope,&identity))){
   if(fd>=0)close(fd);
   failure="The requested path is unsafe, absent or unavailable.";
   goto denied;
  }
  close(fd);
  /* Release the registry while waiting for the human. Revocation invalidates
   * this outstanding review and never waits for it to finish. */
  pthread_mutex_unlock(&paths->lock);
  int choice=temporary_review(run,path,scope);
  pthread_mutex_lock(&paths->lock);
  if(run->revoked||(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user)))goto denied;
  grant=calloc(1,sizeof *grant+strlen(path)+1);
  if(!grant)goto denied;
  grant->task=choice==2?NULL:run;
  grant->scope=scope;
  grant->denied=!choice;
  grant->device=identity.st_dev;
  grant->inode=identity.st_ino;
  strcpy(grant->chat,run->chat);
  strcpy(grant->path,path);
  grant->next=paths->grants;
  paths->grants=grant;
  if(!choice)goto denied;
 }
 int directory=grant->scope==TEMP_DIRECTORY_WRITE;
 int fd=temporary_anchor(grant->path,directory,base,&identity);
 if(fd<0||identity.st_dev!=grant->device||identity.st_ino!=grant->inode||
    !temporary_anchor_allowed(run,fd,&identity,directory)){
  if(fd>=0)close(fd);
  failure="The approved directory identity changed. Revoke access before requesting it again.";
  goto denied;
 }
 if(scope==TEMP_DIRECTORY_WRITE){
#ifdef __APPLE__
  if(!temporary_covered_directory(fd,grant->path,path)){
   close(fd);
   failure="The requested directory is outside the approved path or is unsafe.";
   goto denied;
  }
#endif
  close(fd);
  pthread_mutex_unlock(&paths->lock);
  return result(out,AH_DONE,"Read/write access granted for this directory. Use absolute file paths inside it.");
 }
 if(scope==TEMP_DIRECTORY_LIST){
  const char *relative=path+strlen(grant->path);
  int folder=temporary_directory(fd,*relative?relative+1:relative,0,1);
  close(fd);
  status=temporary_list(folder,args,hooks,cap,timeout,out);
  pthread_mutex_unlock(&paths->lock);
  return status;
 }
 if(directory){
  char relative[PATH_MAX];snprintf(relative,sizeof relative,"%s",path+strlen(grant->path)+1);
  char *last=strrchr(relative,'/');
  snprintf(base,sizeof base,"%s",last?last+1:relative);
  if(last)*last=0;else *relative=0;
  int parent_fd=temporary_directory(fd,relative,0,1);
  close(fd);fd=parent_fd;
 }
 if(fd<0||!temporary_target_allowed(fd,base,scope,&identity)){
  if(fd>=0)close(fd);
  failure="The requested file is outside the approved path or is unsafe.";
  goto denied;
 }
 status=temporary_file(fd,base,path,name,args,hooks,cap,timeout,out);
 close(fd);
 pthread_mutex_unlock(&paths->lock);
 return status;
denied:
 pthread_mutex_unlock(&paths->lock);
 return result(out,status,failure);
}
int dc_project_tools_temporary(ah_tool_service *tools,dc_temporary_paths *paths,const char *chat,
    const char *data_directory,int (*review)(void *,const char *,const char *),void *user){
 if(!tools||!tools->ctx||!paths||!chat||!*chat||strlen(chat)>64||!data_directory)return 0;
 files *s=tools->ctx;
 if(s->root>=0||s->temporary)return 0;
 temporary_path_run *run=calloc(1,sizeof *run);
 if(!run)return 0;
 /* Resolve host-owned paths before exposing any tool. Agent arguments never
  * choose the host's home, workspace base or runtime data directory. */
 if(!realpath(data_directory,run->data)){free(run);return 0;}
 if(temporary_home(run->home)){
  char id[129];const char hex[]="0123456789abcdef";size_t n=strlen(chat);
  for(size_t i=0;i<n;i++){
   unsigned char c=(unsigned char)chat[i];id[2*i]=hex[c>>4];id[2*i+1]=hex[c&15];
  }
  id[2*n]=0;
  int length=snprintf(run->output,sizeof run->output,"%s/Documents/Dunlin/default-ws/chats/%s",run->home,id);
  if(length<0||(size_t)length>=sizeof run->output)*run->output=0;
 }
 run->registry=paths;
 run->review=review;
 run->user=user;
 strcpy(run->chat,chat);
 pthread_mutex_lock(&paths->lock);
 run->next=paths->runs;
 paths->runs=run;
 s->temporary=run;
 pthread_mutex_unlock(&paths->lock);
 return 1;
}
