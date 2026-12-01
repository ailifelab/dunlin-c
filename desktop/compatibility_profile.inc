/* Only declared per-package data is copied. Interpreter caches and other
 * DSH_HOME entries never form part of a reviewed profile transfer. */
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

static int compat_profile_listed(int fd,J *owners,const char *single){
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
  ok=single?eq(name,single):get(owners,name)!=NULL||eq(name,"sessions");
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

static char *compat_profile_read(int folder,const char *file,size_t *length){
 int fd=openat(folder,file,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
 if(fd<0)return NULL;
 struct stat a,b;
 int ok=!fstat(fd,&a)&&S_ISREG(a.st_mode)&&a.st_uid==geteuid()&&a.st_nlink==1&&
    !(a.st_mode&077)&&a.st_size>0&&a.st_size<=COMPAT_PROFILE_MAX_FILE;
 char *bytes=ok?malloc((size_t)a.st_size):NULL;
 size_t used=0;
 while(bytes&&used<(size_t)a.st_size){
  ssize_t n=read(fd,bytes+used,(size_t)a.st_size-used);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)break;
  used+=(size_t)n;
 }
 ok=bytes&&used==(size_t)a.st_size&&!fstatat(folder,file,&b,AT_SYMLINK_NOFOLLOW)&&
    a.st_dev==b.st_dev&&a.st_ino==b.st_ino&&a.st_size==b.st_size&&
    a.st_mtime==b.st_mtime&&a.st_ctime==b.st_ctime&&a.st_mode==b.st_mode&&b.st_nlink==1;
 close(fd);
 J *state=ok?dunlin_json_parse(bytes,used):NULL;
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

static int compat_profile_write(int dest,const char *package,const char *file,const char *bytes,size_t size){
 if(mkdirat(dest,package,0700))return 0;
 int dir=compat_private_directory(dest,package);
 if(dir<0)return 0;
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
 close(dir);
 return ok;
}

static J *compat_profile_scan(dc_store *s,int64_t profile,J *owners,int dest,const dc_hooks *hooks){
 char path[PATH_MAX];
 int home=compat_profile_home(s,profile,0,path,NULL);
 if(home<0)return NULL;
 int data=compat_private_directory(home,".dsh");
 int absent=data<0&&errno==ENOENT;
 close(home);
 J *files=json_object_new_array();
 int ok=files&&(absent||(data>=0&&compat_profile_listed(data,owners,NULL)&&compat_profile_projection(data)));
 size_t total=0;
 if(ok&&data>=0){
  json_object_object_foreach(owners,package,declared){
  const char *file=json_object_get_string(declared);
  if(compat_cancelled(hooks)){ok=0;break;}
  int dir=compat_private_directory(data,package);
  if(dir<0&&errno==ENOENT)continue;
  if(dir<0){ok=0;break;}
  struct stat named;
  ok=compat_profile_listed(dir,NULL,file);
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

static J *compat_profile_review(dc_store *s,int64_t transition){
 int64_t active=compat_active_profile(s),seed=compat_rollback_profile(s,transition,active);
 J *owners=compat_profile_owners(s);
 J *current=owners&&active>=0?compat_profile_scan(s,active,owners,-1,NULL):NULL;
 J *source=current&&seed>=0?(seed==active?json_object_get(current):compat_profile_scan(s,seed,owners,-1,NULL)):NULL;
 json_object_put(owners);
 J *out=source?json_object_new_object():NULL;
 if(out){
  compat_integer(out,"active",active);compat_integer(out,"seed",seed);
  json_object_object_add(out,"currentFiles",json_object_get(current));
  json_object_object_add(out,"files",json_object_get(source));
 }
 json_object_put(source);json_object_put(current);
 return out;
}

static int compat_profile_stage(dc_store *s,J *plan,int64_t selected,char path[PATH_MAX],int *created,const dc_hooks *hooks){
 int home=compat_profile_home(s,selected,1,path,created);
 int dest=-1;
 if(home>=0&&!mkdirat(home,".dsh",0700))dest=compat_private_directory(home,".dsh");
 J *owners=dest>=0?compat_profile_owners(s):NULL;
 J *files=owners?compat_profile_scan(s,json_object_get_int64(get(plan,"seed")),owners,dest,hooks):NULL;
 int ok=files&&json_object_equal(files,get(plan,"files"))&&fsync(dest)==0&&fsync(home)==0;
 if(dest>=0)close(dest);
 if(home>=0)close(home);
 json_object_put(files);json_object_put(owners);
 return ok;
}

static int compat_profile_matches(dc_store *s,J *plan,int64_t selected,int64_t rollback){
 J *current=compat_profile_review(s,rollback),*owners=compat_profile_owners(s);
 J *candidate=owners?compat_profile_scan(s,selected,owners,-1,NULL):NULL;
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
