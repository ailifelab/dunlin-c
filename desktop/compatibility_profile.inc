/* 只复制已声明或经内置适配器识别的资料。解释器缓存不参加环境迁移。 */
enum { COMPAT_PROFILE_MAX_FILE=1048576, COMPAT_PROFILE_MAX_TOTAL=8388608 };

static int compat_private_directory(int parent,const char *name){
 int fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 struct stat st;
 if(fd>=0&&(fstat(fd,&st)||st.st_uid!=geteuid()||(st.st_mode&077))){
  close(fd);errno=EACCES;return -1;
 }
 return fd;
}

static int compat_profile_home(dc_store *s,int64_t profile,int create,char path[PATH_MAX],int *created){
 if(profile<0||(create&&profile==0))return -1;
 char name[32];
 snprintf(name,sizeof name,"%lld",(long long)profile);
 int n=profile?snprintf(path,PATH_MAX,"%s/Compatibility/profiles/%s",s->directory,name):
               snprintf(path,PATH_MAX,"%s/Compatibility/dsh",s->directory);
 if(n<0||n>=PATH_MAX)return -1;
 int root=open(s->directory,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(root<0)return -1;
 int compatibility=compat_private_directory(root,"Compatibility");
 close(root);
 if(compatibility<0)return -1;
 if(!profile){
  int legacy=compat_private_directory(compatibility,"dsh");
  close(compatibility);
  return legacy;
 }
 if(create&&mkdirat(compatibility,"profiles",0700)&&errno!=EEXIST){close(compatibility);return -1;}
 int parent=compat_private_directory(compatibility,"profiles");
 if(create&&parent>=0&&fsync(compatibility)){close(parent);parent=-1;}
 close(compatibility);
 if(parent<0)return -1;
 if(create){
  if(mkdirat(parent,name,0700)){close(parent);return -1;}
  *created=1;
  if(fsync(parent)){close(parent);return -1;}
 }
 int next=compat_private_directory(parent,name);
 close(parent);
 return next;
}

static int compat_profile_remove_entry(const char *path,const struct stat *stat,int type,struct FTW *ftw){
 (void)stat;(void)type;(void)ftw;
 return remove(path);
}

static int64_t compat_active_profile(dc_store *s){
 sqlite3_stmt *q=prep(s,"SELECT profile FROM compatibility_worker_profile WHERE singleton=1");
 int64_t value=q&&sqlite3_step(q)==SQLITE_ROW?sqlite3_column_int64(q,0):-1;
 sqlite3_finalize(q);
 return value;
}

static int64_t compat_rollback_profile(dc_store *s,int64_t transition,int64_t active){
 if(!transition)return active;
 sqlite3_stmt *q=prep(s,"SELECT previous,selected FROM compatibility_profile_transitions WHERE transition=?");
 if(q)sqlite3_bind_int64(q,1,transition);
 int rc=q?sqlite3_step(q):SQLITE_ERROR;
 int64_t value=-1;
 if(rc==SQLITE_ROW&&sqlite3_column_int64(q,1)==active)value=sqlite3_column_int64(q,0);
 if(rc==SQLITE_DONE&&active==0)value=0; /* Receipts from before profiles existed. */
 sqlite3_finalize(q);
 return value;
}

static J *compat_profile_owners(dc_store *s){
 sqlite3_stmt *q=prep(s,
  "SELECT b.package, count(*), count(json_type(v.manifest,'$.compatibilityData')),"
  " min(json_extract(v.manifest,'$.compatibilityData'))"
  " FROM extension_bindings b JOIN extension_versions v"
  " ON v.source=b.source AND v.package=b.package AND v.version=b.version"
  " WHERE json_extract(v.manifest,'$.engines.host')='node-dsh'"
  " GROUP BY b.package HAVING count(json_type(v.manifest,'$.compatibilityData'))>0 ORDER BY b.package LIMIT 129");
 J *owners=json_object_new_object();
 if(owners)json_object_object_add(owners,"storage",json_object_new_string("workspace.json"));
 int rc=SQLITE_ERROR;
 while(q&&owners&&(rc=sqlite3_step(q))==SQLITE_ROW){
  const char *p=(const char*)sqlite3_column_text(q,0);
  if(!p||!*p||strlen(p)>128||p[0]=='.'||eq(p,"storage")||eq(p,"sessions")||
     strspn(p,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.")!=strlen(p)||
     sqlite3_column_int(q,1)!=1||sqlite3_column_int(q,2)!=1||
     !eq((const char*)sqlite3_column_text(q,3),"dunlin.plugin-state.v1")||
     json_object_object_length(owners)==128)break;
  json_object_object_add(owners,p,json_object_new_string("state.json"));
 }
 sqlite3_finalize(q);
 if(rc==SQLITE_DONE)return owners;
 json_object_put(owners);
 return NULL;
}

static int compat_profile_listed(int fd,J *owners,const char *single,int repair){
 int scan=openat(fd,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(scan<0)return 0;
 DIR *dir=fdopendir(scan);
 if(!dir){close(scan);return 0;}
 int ok=1;
 while(ok){
  errno=0;
  struct dirent *entry=readdir(dir);
  if(!entry){ok=errno==0;break;}
  const char *name=entry->d_name;
  if(eq(name,".")||eq(name,".."))continue;
  ok=single?eq(name,single):get(owners,name)!=NULL||eq(name,"sessions")||
      (repair&&(eq(name,"dsh-project-manager")||eq(name,"profiles")));
#ifdef __APPLE__
  if(!single&&repair&&eq(name,"catppuccin-state.json"))ok=1;
#endif
 }
 closedir(dir);
 return ok;
}

/* Native session projections can be rebuilt from canonical C history. No
 * bytes from these runtime directories are needed by the candidate. */
static int compat_profile_projection(int data){
 int fd=compat_private_directory(data,"sessions");
 if(fd<0)return errno==ENOENT;
 DIR *dir=fdopendir(fd);
 if(!dir){close(fd);return 0;}
 int ok=1;
 while(ok){
  errno=0;
  struct dirent *e=readdir(dir);
  if(!e){ok=errno==0;break;}
  const char *name=e->d_name;
  if(eq(name,".")||eq(name,".."))continue;
  if(strncmp(name,"native-",7)||!compat_valid_digest(name+7)){
   ok=0;break;
  }
  int child=compat_private_directory(fd,name);
  ok=child>=0;
  if(child>=0)close(child);
 }
 closedir(dir);
 return ok;
}

static char *compat_profile_bytes(int folder,const char *file,size_t *length,int allow_empty){
 int fd=openat(folder,file,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
 if(fd<0)return NULL;
 struct stat a,b;
 int ok=!fstat(fd,&a)&&S_ISREG(a.st_mode)&&a.st_uid==geteuid()&&a.st_nlink==1&&
    !(a.st_mode&077)&&a.st_size>=(allow_empty?0:1)&&a.st_size<=COMPAT_PROFILE_MAX_FILE;
 char *bytes=ok?malloc((size_t)a.st_size+1):NULL;
 size_t used=0;
 while(bytes&&used<(size_t)a.st_size){
  ssize_t n=read(fd,bytes+used,(size_t)a.st_size-used);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)break;
  used+=(size_t)n;
 }
 ok=bytes&&used==(size_t)a.st_size&&!fstatat(folder,file,&b,AT_SYMLINK_NOFOLLOW)&&
    compat_same_file(&a,&b)&&b.st_nlink==1&&b.st_uid==geteuid();
 close(fd);
 if(!ok){free(bytes);return NULL;}
 *length=used;
 return bytes;
}

static char *compat_profile_read(int folder,const char *file,size_t *length){
 size_t used=0;
 char *bytes=compat_profile_bytes(folder,file,&used,0);
 if(!bytes)return NULL;
 J *state=dunlin_json_parse(bytes,used);
 int ok;
 if(eq(file,"workspace.json")){
  J *unit=get(state,"unit"),*version=get(unit,"version");
  ok=eq(str(unit,"name"),"workspace")&&json_object_is_type(version,json_type_int)&&
     json_object_get_int64(version)==2&&json_object_is_type(get(state,"global"),json_type_object)&&
     json_object_is_type(get(state,"tables"),json_type_object);
 }else{
  J *data=NULL,*major=get(state,"major");
  ok=eq(str(state,"protocol"),"dunlin.plugin-state")&&json_object_is_type(major,json_type_int)&&
     json_object_get_int64(major)==1&&json_object_object_length(state)==3&&
     json_object_object_get_ex(state,"data",&data);
 }
 json_object_put(state);
 if(!ok){free(bytes);return NULL;}
 *length=used;
 return bytes;
}

static int compat_profile_write_file(int dir,const char *file,const char *bytes,size_t size){
 int fd=openat(dir,file,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
 size_t used=0;
 while(fd>=0&&used<size){
  ssize_t n=write(fd,bytes+used,size-used);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)break;
  used+=(size_t)n;
 }
 int ok=fd>=0&&used==size&&fsync(fd)==0;
 if(fd>=0&&close(fd))ok=0;
 if(ok)ok=fsync(dir)==0;
 return ok;
}

static int compat_profile_write(int dest,const char *package,const char *file,const char *bytes,size_t size){
 if(mkdirat(dest,package,0700))return 0;
 int dir=compat_private_directory(dest,package);
 if(dir<0)return 0;
 int ok=compat_profile_write_file(dir,file,bytes,size);
 close(dir);
 return ok;
}

/* 这两个原版插件会留下工作台说明和商城状态。修复时只记录私有普通文件的
 * 摘要，绝不转移这些文件。按固定顺序核对每层目录，未知条目、链接或非空
 * 的项目仓库仍阻止切换。常规切换、新目录和回退不接受这些附加路径。 */
struct compat_retained_path {const char *name;const struct compat_retained_path *children;};
static int compat_retained_dir(int parent,const char *name,const struct compat_retained_path *paths,
                               const char *package,J *retained,size_t *reviewed){
 int dir=compat_private_directory(parent,name);
 if(dir<0)return errno==ENOENT;
 struct stat before,after;
 int scan=openat(dir,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 DIR *stream=scan>=0?fdopendir(scan):NULL;
 if(!stream){if(scan>=0)close(scan);close(dir);return 0;}
 int ok=!fstat(dir,&before);
 while(ok){
  errno=0;
  struct dirent *item=readdir(stream);
  if(!item){ok=errno==0;break;}
  if(eq(item->d_name,".")||eq(item->d_name,".."))continue;
  const struct compat_retained_path *p=paths;
  while(p->name&&!eq(item->d_name,p->name))p++;
  ok=p->name!=NULL;
 }
 closedir(stream);
 for(const struct compat_retained_path *p=paths;ok&&p->name;p++){
  if(p->children){ok=compat_retained_dir(dir,p->name,p->children,package,retained,reviewed);continue;}
  struct stat st;
  if(fstatat(dir,p->name,&st,AT_SYMLINK_NOFOLLOW)&&errno==ENOENT)continue;
  size_t length=0;
  char *bytes=compat_profile_bytes(dir,p->name,&length,1);
  if(!bytes||length>COMPAT_PROFILE_MAX_TOTAL-*reviewed){free(bytes);ok=0;break;}
  *reviewed+=length;
  char digest[65];
  dc_sha256(bytes,length,digest);free(bytes);
  /* 同一看板有多份生成说明。审核需区分各组，不能将不同分组的摘要互换。 */
  char label[128];
  int n=eq(p->name,"AGENTS.md")&&!eq(name,"hub")?snprintf(label,sizeof label,"%s-AGENTS.md",name):
        snprintf(label,sizeof label,"%s",p->name);
  J *row=json_object_new_object();
  if(!row||n<0||(size_t)n>=sizeof label||!put(row,"package",json_object_new_string(package))||
     !put(row,"file",json_object_new_string(label))||!put(row,"sha256",json_object_new_string(digest))||
     json_object_array_add(retained,row)){json_object_put(row);ok=0;}
 }
 ok=ok&&!fstatat(parent,name,&after,AT_SYMLINK_NOFOLLOW)&&compat_same_file(&before,&after);
 close(dir);
 return ok;
}

#ifdef __APPLE__
#include "compatibility_original.inc"
#endif

static int compat_profile_retained(int data,J *owners,J *retained,int checked_manager){
 static const struct compat_retained_path empty[]={{NULL,NULL}},
   hub[]={{"repos",empty},{"groups",empty},{"AGENTS.md",NULL},{NULL,NULL}},
   manager[]={{"hub",hub},{NULL,NULL}},
   market[]={{"log.ndjson",NULL},{"state.json",NULL},{NULL,NULL}},
   web[]={{".dsh-market",market},{NULL,NULL}},
   profiles[]={{"web",web},{NULL,NULL}};
 size_t reviewed=0;
 return (checked_manager||get(owners,"dsh-project-manager")||compat_retained_dir(data,"dsh-project-manager",manager,"dsh-project-manager",retained,&reviewed))&&
        (get(owners,"profiles")||compat_retained_dir(data,"profiles",profiles,"dshmarket",retained,&reviewed));
}

static J *compat_profile_scan(dc_store *s,int64_t profile,J *owners,int dest,const dc_hooks *hooks,J *retained,int repair_candidate){
 char path[PATH_MAX];
 int home=compat_profile_home(s,profile,0,path,NULL);
 if(home<0)return NULL;
 int data=compat_private_directory(home,".dsh");
 int absent=data<0&&errno==ENOENT;
 close(home);
 J *files=json_object_new_array();
 int repair=retained!=NULL;
#ifdef __APPLE__
 repair|=repair_candidate;
#else
 (void)repair_candidate;
#endif
 int ok=files&&(absent||(data>=0&&compat_profile_listed(data,owners,NULL,repair)&&compat_profile_projection(data)));
 size_t total=0;
 int checked_manager=0;
#ifdef __APPLE__
 /* 仅显式修复与该次候选复核可使用原包适配器。普通切换和回退仍按声明处理。 */
 if(ok&&data>=0&&repair)
  ok=compat_original_profile(s,data,owners,dest,hooks,retained,files,&total,&checked_manager);
#endif
 if(ok&&data>=0&&retained)ok=compat_profile_retained(data,owners,retained,checked_manager);
 if(ok&&data>=0){
  json_object_object_foreach(owners,package,declared){
  const char *file=json_object_get_string(declared);
  if(compat_cancelled(hooks)){ok=0;break;}
  int dir=compat_private_directory(data,package);
  if(dir<0&&errno==ENOENT)continue;
  if(dir<0){ok=0;break;}
  struct stat named;
  ok=compat_profile_listed(dir,NULL,file,0);
  if(ok&&fstatat(dir,file,&named,AT_SYMLINK_NOFOLLOW)&&errno==ENOENT){close(dir);continue;}
  size_t length=0;
  char *bytes=ok?compat_profile_read(dir,file,&length):NULL;
  close(dir);
  ok=bytes&&length<=COMPAT_PROFILE_MAX_TOTAL-total;
  if(!ok){free(bytes);break;}
  total+=length;
  char digest[65];
  dc_sha256(bytes,length,digest);
  J *row=json_object_new_object();
  if(row){compat_text(row,"package",package);compat_text(row,"sha256",digest);}
  if(!row||json_object_array_add(files,row)){json_object_put(row);ok=0;}
  if(ok&&dest>=0)ok=compat_profile_write(dest,package,file,bytes,length);
  free(bytes);
  if(!ok)break;
  }
 }
 if(data>=0)close(data);
 if(ok)return files;
 json_object_put(files);
 return NULL;
}

static J *compat_profile_review(dc_store *s,int64_t transition,int repair){
 int64_t active=compat_active_profile(s),seed=compat_rollback_profile(s,transition,active);
 J *owners=compat_profile_owners(s);
 J *retained=repair?json_object_new_array():NULL;
 J *current=owners&&active>=0&&(!repair||retained)?compat_profile_scan(s,active,owners,-1,NULL,retained,0):NULL;
 J *source=current&&seed>=0?(seed==active?json_object_get(current):compat_profile_scan(s,seed,owners,-1,NULL,NULL,0)):NULL;
 json_object_put(owners);
 J *out=source?json_object_new_object():NULL;
 if(out){
  compat_integer(out,"active",active);compat_integer(out,"seed",seed);
  json_object_object_add(out,"currentFiles",json_object_get(current));
  json_object_object_add(out,"files",json_object_get(source));
  if(retained)json_object_object_add(out,"retainedFiles",json_object_get(retained));
 }
 json_object_put(retained);json_object_put(source);json_object_put(current);
 return out;
}

static int compat_profile_stage(dc_store *s,J *plan,int64_t selected,char path[PATH_MAX],int *created,const dc_hooks *hooks){
 int home=compat_profile_home(s,selected,1,path,created);
 int dest=-1;
 if(home>=0&&!mkdirat(home,".dsh",0700))dest=compat_private_directory(home,".dsh");
 J *owners=dest>=0?compat_profile_owners(s):NULL;
 J *expected=get(plan,"retainedFiles"),*retained=expected?json_object_new_array():NULL;
 J *files=owners&&(!expected||retained)?compat_profile_scan(s,json_object_get_int64(get(plan,"seed")),owners,dest,hooks,retained,0):NULL;
 int ok=files&&json_object_equal(files,get(plan,"files"))&&(!expected||json_object_equal(expected,retained))&&
   fsync(dest)==0&&fsync(home)==0;
 json_object_put(retained);
 if(dest>=0)close(dest);
 if(home>=0)close(home);
 json_object_put(files);json_object_put(owners);
 return ok;
}

static int compat_profile_matches(dc_store *s,J *plan,int64_t selected,int64_t rollback){
 J *current=compat_profile_review(s,rollback,get(plan,"retainedFiles")!=NULL),*owners=compat_profile_owners(s);
 J *candidate=owners?compat_profile_scan(s,selected,owners,-1,NULL,NULL,get(plan,"retainedFiles")!=NULL):NULL;
 int ok=current&&candidate&&json_object_equal(current,plan)&&json_object_equal(candidate,get(plan,"files"));
 json_object_put(candidate);json_object_put(current);json_object_put(owners);
 return ok;
}

static int compat_profile_publish(dc_store *s,int64_t transition,J *profile){
 if(!profile)return 1;
 sqlite3_stmt *q=prep(s,"INSERT INTO compatibility_profile_transitions(transition,previous,selected) VALUES(?1,?2,?1)");
 if(q){sqlite3_bind_int64(q,1,transition);sqlite3_bind_int64(q,2,json_object_get_int64(get(profile,"active")));}
 if(!step(q))return 0;
 q=prep(s,"UPDATE compatibility_worker_profile SET profile=? WHERE singleton=1");
 if(q)sqlite3_bind_int64(q,1,transition);
 return step(q)&&sqlite3_changes(s->db)==1;
}
