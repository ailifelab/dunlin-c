/* The optional compatibility host owns engine launch. Desktop owns the reviewed
 * selection, its exact identity, and the transition receipts. */
static int compatibility_engine_schema(dc_store *s){
 return sql(s,
  "CREATE TABLE IF NOT EXISTS compatibility_engine_identity(singleton INTEGER PRIMARY KEY CHECK(singleton=1),identity TEXT NOT NULL);"
  "CREATE TABLE IF NOT EXISTS compatibility_asset_releases(digest TEXT PRIMARY KEY,path TEXT NOT NULL UNIQUE);"
  "CREATE TABLE IF NOT EXISTS compatibility_engine_transitions("
  " id INTEGER PRIMARY KEY AUTOINCREMENT,plan TEXT NOT NULL,review TEXT NOT NULL,previous INTEGER NOT NULL DEFAULT 0,"
  " state TEXT NOT NULL DEFAULT 'preparing',error TEXT NOT NULL DEFAULT '',"
  " started INTEGER NOT NULL DEFAULT(unixepoch()),stopped INTEGER,finished INTEGER);"
  "CREATE TABLE IF NOT EXISTS compatibility_storage_snapshots("
  " transition INTEGER NOT NULL,source TEXT NOT NULL,package TEXT NOT NULL,value TEXT,"
  " PRIMARY KEY(transition,source,package));"
  "CREATE INDEX IF NOT EXISTS compatibility_storage_owner ON compatibility_storage_snapshots(source,package);"
  "CREATE TABLE IF NOT EXISTS compatibility_worker_profile(singleton INTEGER PRIMARY KEY CHECK(singleton=1),profile INTEGER NOT NULL);"
  "INSERT OR IGNORE INTO compatibility_worker_profile(singleton,profile) VALUES(1,0);"
  "CREATE TABLE IF NOT EXISTS compatibility_profile_transitions(transition INTEGER PRIMARY KEY,"
  " previous INTEGER NOT NULL,selected INTEGER NOT NULL);"
  "UPDATE compatibility_environment SET desired=0,state='faulted',error='compatibility_transition_unknown'"
  " WHERE EXISTS(SELECT 1 FROM compatibility_engine_transitions WHERE state IN('switching','stopped'));"
  "UPDATE compatibility_engine_transitions SET state='unknown',error='compatibility_transition_interrupted',finished=unixepoch()"
  " WHERE state IN('switching','stopped');"
  "UPDATE compatibility_engine_transitions SET state='cancelled',error='compatibility_preparation_interrupted',finished=unixepoch()"
  " WHERE state='preparing';");
}

static void compat_text(J *object,const char *key,const char *value){
 json_object_object_add(object,key,json_object_new_string(value?value:""));
}
static void compat_integer(J *object,const char *key,int64_t value){
 json_object_object_add(object,key,json_object_new_int64(value));
}
static int compat_cancelled(const dc_hooks *hooks){
 return hooks&&hooks->cancelled&&hooks->cancelled(hooks->user);
}

#include "compatibility_storage.inc"

static int compat_same_file(const struct stat *first,const struct stat *last){
#if defined(__APPLE__)
 const struct timespec mtime=first->st_mtimespec,mtime_last=last->st_mtimespec;
 const struct timespec ctime=first->st_ctimespec,ctime_last=last->st_ctimespec;
#else
 const struct timespec mtime=first->st_mtim,mtime_last=last->st_mtim;
 const struct timespec ctime=first->st_ctim,ctime_last=last->st_ctim;
#endif
 return first->st_dev==last->st_dev&&first->st_ino==last->st_ino&&
    first->st_mode==last->st_mode&&first->st_size==last->st_size&&
    mtime.tv_sec==mtime_last.tv_sec&&mtime.tv_nsec==mtime_last.tv_nsec&&
    ctime.tv_sec==ctime_last.tv_sec&&ctime.tv_nsec==ctime_last.tv_nsec;
}

static unsigned compat_timeout_remaining(uint64_t deadline,unsigned limit){
 if(!deadline)return limit;
 struct timespec now;
 if(clock_gettime(CLOCK_MONOTONIC,&now))return 0;
 uint64_t elapsed=(uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
 if(elapsed>=deadline)return 0;
 uint64_t remaining=deadline-elapsed;
 return remaining<limit?(unsigned)remaining:limit;
}

static int compat_deadline_expired(uint64_t deadline){
 return !compat_timeout_remaining(deadline,1);
}

#ifdef DUNLIN_SEALED_SCRIPT_IMAGE
static int compat_copy_script_block(int image,const void *data,size_t size){
 const unsigned char *bytes=data;
 while(size){
  ssize_t count=write(image,bytes,size);
  if(count<0&&errno==EINTR)continue;
  if(count<=0)return 0;
  bytes+=count;
  size-=(size_t)count;
 }
 return 1;
}
#endif

static int compat_observe_digest(const char *path,off_t limit,char digest[65],struct stat *observed,
    uint64_t deadline,int script_image){
#ifndef DUNLIN_SEALED_SCRIPT_IMAGE
 (void)script_image;
#endif
 if(compat_deadline_expired(deadline))return 0;
 int fd=open(path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
 if(fd<0)return 0;
 struct stat initial,after,named;
 EVP_MD_CTX *hash=EVP_MD_CTX_new();
 int ok=hash&&!fstat(fd,&initial)&&S_ISREG(initial.st_mode)&&initial.st_size>0&&
        initial.st_size<=limit&&EVP_DigestInit_ex(hash,EVP_sha256(),NULL)==1;
 off_t total=0;
 unsigned char block[65536],bytes[EVP_MAX_MD_SIZE];
 while(ok){
  if(compat_deadline_expired(deadline)){ok=0;break;}
  ssize_t size=read(fd,block,sizeof block);
  if(size<0&&errno==EINTR)continue;
  if(!size)break;
  ok=size>0&&size<=initial.st_size-total&&EVP_DigestUpdate(hash,block,(size_t)size)==1;
#ifdef DUNLIN_SEALED_SCRIPT_IMAGE
  if(ok&&script_image>=0)ok=compat_copy_script_block(script_image,block,(size_t)size);
#endif
  if(ok)total+=size;
 }
 unsigned n=0;
 if(ok)ok=total==initial.st_size&&!fstat(fd,&after)&&!lstat(path,&named)&&
    compat_same_file(&initial,&after)&&compat_same_file(&after,&named)&&
    EVP_DigestFinal_ex(hash,bytes,&n)==1&&n==32&&!compat_deadline_expired(deadline);
 close(fd);EVP_MD_CTX_free(hash);
 if(ok){
  for(unsigned i=0;i<n;i++)snprintf(digest+2*i,3,"%02x",bytes[i]);
  if(observed)*observed=after;
 }
 return ok;
}

static int compatibility_file_digest(const char *path,off_t limit,char digest[65]){
 return compat_observe_digest(path,limit,digest,NULL,0,-1);
}

static void compat_clear_script_image(extension_state *host){
#ifdef DUNLIN_SEALED_SCRIPT_IMAGE
 if(host->script_image){close(host->script_image);host->script_image=0;}
#else
 (void)host;
#endif
}

static void compat_prepare_script_image(extension_state *host,J *identity){
#ifdef DUNLIN_SEALED_SCRIPT_IMAGE
 const char *node=str(identity,"path");
 char digest[65];
 struct stat source, image_info;
 if(!node||access("/usr/libexec/dunlin-script-exec",X_OK))return;
 /* MFD_EXEC was added after Bionic. Retry without it only on old kernels. */
#ifndef MFD_EXEC
#define MFD_EXEC 0x0010U
#endif
 unsigned flags=MFD_CLOEXEC|MFD_ALLOW_SEALING;
 int image=(int)syscall(SYS_memfd_create,"dunlin-node",flags|MFD_EXEC);
 if(image<0&&errno==EINVAL)image=(int)syscall(SYS_memfd_create,"dunlin-node",flags);
 if(image<0)return;
 if(!fstat(image,&image_info)&&(image_info.st_mode&S_IXUSR)&&
    compat_observe_digest(node,268435456,digest,&source,0,image)&&eq(digest,str(identity,"sha256"))&&
    !fcntl(image,F_ADD_SEALS,DUNLIN_SCRIPT_SEALS)&&dunlin_script_image_sealed(image)){
  int retained=fcntl(image,F_DUPFD_CLOEXEC,5);
  if(retained>=0){
   compat_clear_script_image(host);
   host->script_image=retained;
   host->script_source=source;
   memcpy(host->script_digest,digest,sizeof digest);
  }
 }
 close(image);
#else
 (void)host;(void)identity;
#endif
}

static int compat_observe_node(extension_state *host,const char *node,char digest[65],
    struct stat *node_file,uint64_t deadline,int *image){
#ifdef DUNLIN_SEALED_SCRIPT_IMAGE
 if(image&&host->script_image&&eq(host->node,node)&&!compat_deadline_expired(deadline)){
  struct stat named;
  if(!lstat(node,&named)&&compat_same_file(&host->script_source,&named)){
   *node_file=named;
   memcpy(digest,host->script_digest,65);
  }else if(!compat_observe_digest(node,268435456,digest,node_file,deadline,-1)||
           !eq(digest,host->script_digest))return 0;
  *image=fcntl(host->script_image,F_DUPFD_CLOEXEC,5);
  return *image>=0;
 }
#else
 (void)host;(void)image;
#endif
 return compat_observe_digest(node,268435456,digest,node_file,deadline,-1);
}

static int compat_manifest_digest(const char *root,char hash[65]){
 char manifest[PATH_MAX];
 int n=snprintf(manifest,sizeof manifest,"%s/assets.json",root);
 return n>0&&n<(int)sizeof manifest&&compatibility_file_digest(manifest,4194304,hash);
}

static int compat_valid_digest(const char *digest){
 return digest&&strlen(digest)==64&&strspn(digest,"0123456789abcdef")==64;
}

#include "compatibility_profile.inc"

static int compat_registered_assets(dc_store *s,const char *digest,char root[PATH_MAX]){
 if(!compat_valid_digest(digest))return 0;
 sqlite3_stmt *q=prep(s,"SELECT path FROM compatibility_asset_releases WHERE digest=?");
 if(q)bind(q,1,digest);
 const char *path=q&&sqlite3_step(q)==SQLITE_ROW?(const char*)sqlite3_column_text(q,0):NULL;
 int ok=path&&realpath(path,root)&&eq(root,path);
 sqlite3_finalize(q);
 return ok;
}

static const dc_environment_release *compat_resolve_release(extension_state *host,const char *root,
    dc_environment_release *legacy){
 if(host->resolve_release)return host->resolve_release(root);
 *legacy=(dc_environment_release){host->provider->version,host->provider->baseline};
 return legacy;
}

static int compat_register_assets(dc_store *s,extension_state *host,const char *directory,
    const char *digest,const char *version){
 char root[PATH_MAX],found[PATH_MAX],actual[65];
 if(!compat_valid_digest(digest)||!directory||directory[0]!='/'||!realpath(directory,root)||
    !compat_manifest_digest(root,actual)||!eq(actual,digest))return 0;
 dc_environment_release legacy;
 const dc_environment_release *release=compat_resolve_release(host,root,&legacy);
 if(!release||(version&&!eq(version,release->version)))return 0;
 sqlite3_stmt *q=prep(s,"INSERT INTO compatibility_asset_releases(digest,path) VALUES(?,?)"
    " ON CONFLICT(digest) DO NOTHING");
 if(q){bind(q,1,digest);bind(q,2,root);}
 return step(q)&&compat_registered_assets(s,digest,found)&&eq(root,found);
}

#if defined(__APPLE__)
#include "compatibility_mount_macos.inc"
static int compat_authenticated_bundle_assets(const char *);
#endif

static J *compat_observe_identity(dc_store *s,extension_state *host,const char *selected,
    const char *asset_digest,struct stat *node_file,uint64_t deadline,int *image,char root[PATH_MAX]){
 char node[PATH_MAX],engine_hash[65],manifest_hash[65];
 if(!host->provider||!selected||selected[0]!='/'||!realpath(selected,node)||access(node,X_OK))return NULL;
 if(asset_digest){
  if(!compat_registered_assets(s,asset_digest,root))return NULL;
 }else if(!host->assets||!realpath(host->assets,root))return NULL;
 if(!compat_observe_node(host,node,engine_hash,node_file,deadline,image)||!compat_manifest_digest(root,manifest_hash)||
    (asset_digest&&!eq(asset_digest,manifest_hash)))return NULL;
 dc_environment_release legacy;
 const dc_environment_release *release=compat_resolve_release(host,root,&legacy);
 if(!release)return NULL;
 const char *recorded=root;
#if defined(__APPLE__)
 char source[PATH_MAX];
 /* 外部资产始终绑定原来的精确目录。应用内资产仍校验清单、引擎和所有签名。 */
 if(!asset_digest&&compat_mapped_source(root,source)&&compat_authenticated_bundle_assets(root))recorded=source;
#endif
 J *identity=json_object_new_object();
 if(identity){
  compat_text(identity,"path",node);compat_text(identity,"sha256",engine_hash);
  compat_text(identity,"assets",recorded);compat_text(identity,"assetSha256",manifest_hash);
  compat_text(identity,"engine",release->version);compat_text(identity,"baseline",release->baseline);
  if(asset_digest)compat_text(identity,"assetDigest",asset_digest);
 }
 return identity;
}

static J *compatibility_identity(dc_store *s,extension_state *host,const char *selected,const char *asset_digest){
 char root[PATH_MAX];
 return compat_observe_identity(s,host,selected,asset_digest,NULL,0,NULL,root);
}

static J *compat_stored_identity(dc_store *s){
 sqlite3_stmt *q=prep(s,"SELECT identity FROM compatibility_engine_identity WHERE singleton=1");
 J *identity=NULL;
 if(q&&sqlite3_step(q)==SQLITE_ROW){
  const char *raw=(const char*)sqlite3_column_text(q,0);
  identity=dunlin_json_parse(raw,(size_t)sqlite3_column_bytes(q,0));
 }
 sqlite3_finalize(q);
 return identity;
}

/* Keep the historical approval for app rollback, but give live reviews the
 * exact identity with which the current worker was started. */
static J *compat_live_identity(dc_store *s,extension_state *host){
 return host->observed_bundled_identity?json_object_get(host->observed_bundled_identity):compat_stored_identity(s);
}

#if defined(__APPLE__)
static int compat_authenticated_bundle_assets(const char *assets){
 SecCodeRef running=NULL;
 SecStaticCodeRef bundle=NULL;
 SecRequirementRef requirement=NULL;
 CFURLRef url=NULL;
 char path[PATH_MAX],canonical[PATH_MAX],expected[PATH_MAX];
 int matches=0;
 if(SecCodeCopySelf(kSecCSDefaultFlags,&running)==errSecSuccess&&
    SecCodeCopyStaticCode(running,kSecCSDefaultFlags,&bundle)==errSecSuccess&&
    SecCodeCopyPath(bundle,kSecCSDefaultFlags,&url)==errSecSuccess&&
    CFURLGetFileSystemRepresentation(url,true,(UInt8 *)path,sizeof path)&&realpath(path,canonical)){
  int length=snprintf(expected,sizeof expected,"%s/Contents/Resources/ExtensionAssets",canonical);
  /* 只为运行中且通过签名检查的 Copilot 自身资源证明归属。 */
  matches=length>=0&&length<(int)sizeof expected&&eq(expected,assets)&&
   SecRequirementCreateWithString(CFSTR("anchor apple generic and "
    "certificate 1[field.1.2.840.113635.100.6.2.6] exists and "
    "certificate leaf[field.1.2.840.113635.100.6.1.13] exists and "
    "certificate leaf[subject.OU] = \"75MD457NV7\" and "
    "(identifier \"org.dunlin.desktop\" or identifier \"org.dunlin.desktop.acceptance\")"),
    kSecCSDefaultFlags,&requirement)==errSecSuccess&&
   SecCodeCheckValidity(running,kSecCSDefaultFlags,requirement)==errSecSuccess&&
   SecStaticCodeCheckValidity(bundle,kSecCSStrictValidate|kSecCSCheckAllArchitectures|kSecCSCheckNestedCode,
    requirement)==errSecSuccess;
 }
 if(url)CFRelease(url);
 if(requirement)CFRelease(requirement);
 if(bundle)CFRelease(bundle);
 if(running)CFRelease(running);
 return matches;
}

static int compat_bundled_resigning_equivalent(J *saved,J *live){
 /* The local 90/92 delivery carries the exact six pre-sign inputs recorded
  * by Build 130. Between signed 129 and 130 only the CMS payloads differ. */
 static const char local_delivery[]="c60844c3115b2501348199bef62d2347c092f35797e427f32fac32d155f41eff";
 static const char build129[]="361847452118a6bfe3aa636b7c55020991c40c751a09cb390c16ad507107b349";
 static const char build130[]="514046f92377bceeb1215847af5c76b900a031135f21db961e083f77e5f94964";
 const char *before=str(saved,"assetSha256"),*after=str(live,"assetSha256");
 if(!((eq(after,build130)&&(eq(before,build129)||eq(before,local_delivery)))||
      (eq(before,build130)&&eq(after,build129))))return 0;
 static const char *const fields[]={"path","sha256","assets","engine","baseline"};
 if(json_object_object_length(saved)!=6||json_object_object_length(live)!=6)return 0;
 for(size_t i=0;i<sizeof fields/sizeof *fields;i++)
  if(!eq(str(saved,fields[i]),str(live,fields[i])))return 0;
 return compat_authenticated_bundle_assets(str(live,"assets"));
}
#else
static int compat_bundled_resigning_equivalent(J *saved,J *live){(void)saved;(void)live;return 0;}
#endif

static int compat_target_current(dc_store *s,extension_state *host,J *target){
 J *actual=compatibility_identity(s,host,str(target,"path"),str(target,"assetDigest"));
 int match=actual&&json_object_equal(actual,target);
 json_object_put(actual);
 return match;
}
static int compat_assets_eligible(dc_store *s,J *identity){
 return !str(identity,"assetDigest")||dc_catalog_compatibility_assets_available(s,str(identity,"assets"));
}
static int compat_store_active(dc_store *s,J *identity){
 sqlite3_stmt *q=prep(s,
  "INSERT INTO compatibility_engine_identity(singleton,identity) VALUES(1,?)"
  " ON CONFLICT(singleton) DO UPDATE SET identity=excluded.identity");
 if(q)bind(q,1,json_object_to_json_string_ext(identity,JSON_C_TO_STRING_PLAIN));
 if(!step(q))return 0;
 q=prep(s,"UPDATE compatibility_environment SET desired=1,state='ready',node=?,generation=generation+1,error=''");
 if(q)bind(q,1,str(identity,"path"));
 return step(q)&&sqlite3_changes(s->db)==1;
}
static int compat_publish_initial(dc_store *s,J *identity){
 if(!sql(s,"BEGIN IMMEDIATE"))return 0;
 int ok=compat_store_active(s,identity)&&sql(s,"COMMIT");
 if(!ok)sql(s,"ROLLBACK");
 return ok;
}

static J *compat_affected(dc_store *s){
 sqlite3_stmt *q=prep(s,
  "SELECT b.source,b.package,b.version,b.runtime_instance,v.digest,v.manifest,coalesce(c.config,'{}')"
  " FROM extension_bindings b JOIN extension_versions v"
  " ON v.source=b.source AND v.package=b.package AND v.version=b.version"
  " LEFT JOIN extension_configuration c ON c.source=v.source AND c.package=v.package AND c.version=v.version"
  " WHERE b.enabled=1 AND json_extract(v.manifest,'$.engines.host')='node-dsh' ORDER BY b.source,b.package LIMIT 129");
 J *affected=json_object_new_array();
 int rc=SQLITE_ERROR;
 while(affected&&q&&(rc=sqlite3_step(q))==SQLITE_ROW){
  if(json_object_array_length(affected)==128)break;
  J *package=json_object_new_object();
  if(!package)break;
  const char *keys[]={"source","package","version","instance","sha256"};
  for(int i=0;i<5;i++)compat_text(package,keys[i],(const char*)sqlite3_column_text(q,i));
  J *manifest=dunlin_json_parse((const char*)sqlite3_column_text(q,5),(size_t)sqlite3_column_bytes(q,5));
  char digest[65];
  dc_sha256(sqlite3_column_text(q,6),(size_t)sqlite3_column_bytes(q,6),digest);
  compat_text(package,"configSha256",digest);
  J *dependencies=get(manifest,"dependencies");
  if(dependencies)json_object_object_add(package,"dependencies",json_object_get(dependencies));
  json_object_put(manifest);json_object_array_add(affected,package);
 }
 sqlite3_finalize(q);
 if(rc==SQLITE_DONE)return affected;
 json_object_put(affected);return NULL;
}

static J *compat_last_published(dc_store *s,sqlite3_int64 *transition){
 sqlite3_stmt *q=prep(s,"SELECT id,plan,state FROM compatibility_engine_transitions WHERE state IN('published','unknown','switching','stopped') ORDER BY id DESC LIMIT 1");
 J *result=NULL;
 if(q&&sqlite3_step(q)==SQLITE_ROW&&eq((const char*)sqlite3_column_text(q,2),"published")){
  *transition=sqlite3_column_int64(q,0);
  result=dunlin_json_parse((const char*)sqlite3_column_text(q,1),(size_t)sqlite3_column_bytes(q,1));
 }
 sqlite3_finalize(q);
 return result;
}

static J *compat_build_plan(dc_store *s,extension_state *host,J *request,const char **error){
 if(json_object_object_get_ex(request,"assets",NULL)){
  *error="compatibility_assets_selection_unsupported";
  return NULL;
 }
 int repair=0;
#ifdef __APPLE__
 /* 应用升级或系统 Node 换版后，恢复必须拒绝旧授权。显式修复只在旧进程
  * 已停止时使用存档作对照，候选仍走完整的预览、复核、独立资料及切换回执。 */
 if(json_object_object_get_ex(request,"repair",NULL)){
  J *flag=get(request,"repair");
  if(!json_object_is_type(flag,json_type_boolean)||!json_object_get_boolean(flag)||
     json_object_object_get_ex(request,"assetDigest",NULL)||json_object_object_get_ex(request,"rollback",NULL)){
   *error="compatibility_invalid_repair";return NULL;
  }
  repair=1;
 }
#endif
 *error=repair?"compatibility_repair_state_changed":"compatibility_engine_not_running";
 if(repair?dc_worker_alive(host->dsh):!dc_worker_alive(host->dsh))return NULL;
 J *from=repair?compat_stored_identity(s):compat_live_identity(s,host),*to=NULL,*affected=NULL,*plan=NULL,*previous=NULL,*storage=NULL,*restore=NULL,*profile=NULL;
 if(!from||(repair?(!str(from,"path")||!str(from,"assets")||!compat_valid_digest(str(from,"sha256"))||
    !compat_valid_digest(str(from,"assetSha256"))||!str(from,"engine")||!str(from,"baseline")):
    !eq(host->node,str(from,"path")))){
  *error="compatibility_engine_identity_unavailable";
  goto done;
 }
 if(!repair&&!compat_target_current(s,host,from)){
  *error="compatibility_current_engine_changed";
  goto done;
 }
 sqlite3_int64 rollback_id=0;
 J *revert=get(request,"rollback");
 int selects_assets=json_object_object_get_ex(request,"assetDigest",NULL);
 const char *asset_digest=selects_assets?str(request,"assetDigest"):str(from,"assetDigest");
 if(selects_assets&&(!compat_valid_digest(asset_digest)||json_object_object_get_ex(request,"rollback",NULL))){
  *error="compatibility_invalid_asset_selection";goto done;
 }
 if(revert){
  if(!json_object_is_type(revert,json_type_int)||json_object_get_int64(revert)<=0||
     json_object_get_uint64(revert)>INT64_MAX){
   *error="compatibility_rollback_unavailable";goto done;
  }
  previous=compat_last_published(s,&rollback_id);
  if(!previous||rollback_id!=json_object_get_int64(revert)||
     !json_object_equal(from,get(previous,"target"))||!compat_target_current(s,host,get(previous,"current"))){
   *error="compatibility_rollback_unavailable";goto done;
  }
  to=json_object_get(get(previous,"current"));
  restore=get(previous,"clientStorage");
  if(restore&&!compat_storage_snapshot_matches(s,rollback_id,restore)){
   *error="compatibility_storage_recovery_unavailable";goto done;
  }
 }else{
  const char *node=str(request,"node");
  if(selects_assets&&!json_object_object_get_ex(request,"node",NULL))node=str(from,"path");
  to=compatibility_identity(s,host,node,asset_digest);
 }
 if(!to){*error="compatibility_candidate_identity_unavailable";goto done;}
 if(!compat_assets_eligible(s,to)){*error="compatibility_asset_release_unavailable";goto done;}
 if(repair?json_object_equal(from,to):(eq(str(from,"path"),str(to,"path"))&&eq(str(from,"assets"),str(to,"assets")))){
  *error="compatibility_engine_already_selected";goto done;
 }
 affected=compat_affected(s);
 if(!affected){*error="compatibility_affected_packages_unavailable";goto done;}
 /* On rollback, only the keys that will be restored need a new checkpoint. */
 storage=compat_storage_current(s,restore?restore:affected);
 if(!storage){*error="compatibility_storage_review_unavailable";goto done;}
 if(host->prepare_profile){
  profile=compat_profile_review(s,rollback_id,repair);
  if(!profile){*error="compatibility_profile_unsupported";goto done;}
  J *recorded=get(previous,"workerProfile");
  if(recorded&&!json_object_equal(get(profile,"files"),get(recorded,"currentFiles"))){
   *error="compatibility_profile_recovery_unavailable";goto done;
  }
 }
 sqlite3_stmt *q=prep(s,repair?
  "SELECT generation,desired FROM compatibility_environment WHERE node=? AND ((desired=1 AND state='stopped')"
  " OR (desired=0 AND state='off' AND (SELECT profile FROM compatibility_worker_profile WHERE singleton=1)>0))"
  " AND NOT EXISTS(SELECT 1 FROM compatibility_engine_transitions WHERE state IN('switching','stopped'))":
  "SELECT generation FROM compatibility_environment WHERE state='ready' AND desired=1");
 if(repair&&q)bind(q,1,str(from,"path"));
 int64_t generation=q&&sqlite3_step(q)==SQLITE_ROW?sqlite3_column_int64(q,0):0;
 int disabled=repair&&generation>0&&!sqlite3_column_int(q,1);
 sqlite3_finalize(q);
 if(generation<1||generation==INT64_MAX){*error="compatibility_engine_not_running";goto done;}
 plan=json_object_new_object();
 if(!plan){*error="storage_error";goto done;}
 compat_integer(plan,"generation",generation);
 if(repair)json_object_object_add(plan,"repair",json_object_new_boolean(1));
 if(disabled)json_object_object_add(plan,"wasDisabled",json_object_new_boolean(1));
 if(rollback_id)compat_integer(plan,"rollback",rollback_id);
 json_object_object_add(plan,"current",json_object_get(from));
 json_object_object_add(plan,"target",json_object_get(to));
 json_object_object_add(plan,"affected",json_object_get(affected));
 json_object_object_add(plan,"clientStorage",json_object_get(storage));
 if(restore)json_object_object_add(plan,"restoreClientStorage",json_object_get(restore));
 if(profile)json_object_object_add(plan,"workerProfile",json_object_get(profile));
 const char *raw=json_object_to_json_string_ext(plan,JSON_C_TO_STRING_PLAIN);
 char review[65];dc_sha256(raw,strlen(raw),review);compat_text(plan,"review",review);
 *error=NULL;
done:
 json_object_put(from);json_object_put(to);json_object_put(affected);json_object_put(previous);json_object_put(storage);json_object_put(profile);
 return plan;
}

static int compat_transition_receipt(dc_store *s,sqlite3_int64 transition,
    const char *from,const char *to,const char *error){
 sqlite3_stmt *q=prep(s,
  "UPDATE compatibility_engine_transitions SET state=?1,error=?2,"
  " stopped=CASE WHEN ?1='stopped' THEN unixepoch() ELSE stopped END,"
  " finished=CASE WHEN ?1 IN('switching','stopped') THEN NULL ELSE unixepoch() END WHERE id=?3 AND state=?4");
 if(q){bind(q,1,to);bind(q,2,error);sqlite3_bind_int64(q,3,transition);bind(q,4,from);}
 return step(q)&&sqlite3_changes(s->db)==1;
}
static void compat_transition_unknown(dc_store *s,sqlite3_int64 transition,const char *phase,const char *error){
 sql(s,"UPDATE compatibility_environment SET desired=0,state='faulted',error='compatibility_transition_unknown'");
 compat_transition_receipt(s,transition,phase,"unknown",error);
}
static int compat_pause_affected(dc_store *s){
 return sql(s,
  "UPDATE extension_bindings SET enabled=0,runtime_instance='' WHERE enabled=1"
  " AND EXISTS(SELECT 1 FROM extension_versions v WHERE v.source=extension_bindings.source"
  " AND v.package=extension_bindings.package AND v.version=extension_bindings.version"
  " AND json_extract(v.manifest,'$.engines.host')='node-dsh')");
}
static int compat_begin_switch(dc_store *s,sqlite3_int64 transition,J *plan){
 if(!sql(s,"BEGIN IMMEDIATE"))return 0;
 int ok=compat_storage_checkpoint(s,transition,get(plan,"clientStorage"))&&
   compat_transition_receipt(s,transition,"preparing","switching","")&&sql(s,"COMMIT");
 if(!ok)sql(s,"ROLLBACK");
 return ok;
}
static int compat_commit_switch(dc_store *s,sqlite3_int64 transition,J *plan){
 if(!sql(s,"BEGIN IMMEDIATE"))return 0;
 J *profile=get(plan,"workerProfile");
 int ok=(!profile||compat_profile_matches(s,profile,transition,json_object_get_int64(get(plan,"rollback"))))&&
   compat_storage_apply(s,plan)&&compat_pause_affected(s)&&compat_store_active(s,get(plan,"target"))&&
   compat_profile_publish(s,transition,profile)&&
   compat_storage_collect(s,transition)&&
   compat_transition_receipt(s,transition,"stopped","published","")&&sql(s,"COMMIT");
 if(!ok)sql(s,"ROLLBACK");
 return ok;
}

static J *compat_reviewed_switch(dc_store *s,extension_state *host,J *request,const dc_hooks *hooks){
 if(!sqlite3_get_autocommit(s->db))return fail("extension_transaction_busy");
 if(compat_cancelled(hooks))return fail("cancelled");
 const char *review=str(request,"review"),*error=NULL;
 if(!review||strlen(review)!=64)return fail("compatibility_switch_review_required");
 J *plan=compat_build_plan(s,host,request,&error);
 if(!plan)return fail(error);
 if(!eq(review,str(plan,"review"))){json_object_put(plan);return fail("compatibility_switch_plan_changed");}
 J *target=get(plan,"target");
 const char *root=str(target,"assets");
#if defined(__APPLE__)
 /* 重新确认实际执行路径与审核路径的关系。映射消失或来源变化时停止，
  * 不允许退回到另一个可写目录启动。 */
 char actual_root[PATH_MAX],origin[PATH_MAX];
 if(!str(target,"assetDigest")){
  if(!host->assets||!realpath(host->assets,actual_root)||(!eq(actual_root,root)&&
     !(compat_mapped_source(actual_root,origin)&&eq(origin,root)&&compat_authenticated_bundle_assets(actual_root)))){
   json_object_put(plan);return fail("compatibility_candidate_identity_changed");
  }
  root=actual_root;
 }
#endif
 sqlite3_stmt *q=prep(s,"INSERT INTO compatibility_engine_transitions(plan,review,previous) VALUES(?,?,?)");
 if(q){
  bind(q,1,json_object_to_json_string_ext(plan,JSON_C_TO_STRING_PLAIN));bind(q,2,review);
  sqlite3_bind_int64(q,3,json_object_get_int64(get(plan,"rollback")));
 }
 if(!step(q)){json_object_put(plan);return fail("compatibility_switch_receipt_unavailable");}
 sqlite3_int64 transition=sqlite3_last_insert_rowid(s->db);
 char *warning=NULL,*actual=NULL;
 char *managed_root=str(target,"assetDigest")?strdup(root):NULL;
 J *profile=get(plan,"workerProfile");
 char next_home[PATH_MAX];
 int created=0,retain_profile=0;
 dc_worker *next=NULL;
 if(str(target,"assetDigest")&&!managed_root)error="out_of_memory";
 else if(profile){
  if(!compat_profile_stage(s,profile,transition,next_home,&created,hooks))error="compatibility_profile_stage_failed";
  else next=host->prepare_profile(s->directory,root,str(target,"path"),next_home,hooks,&warning,&actual);
 }
 else next=host->provider->prepare(s->directory,root,str(target,"path"),0,hooks,&warning,&actual);
 if(compat_cancelled(hooks)||eq(warning,"cancelled"))error="cancelled";
 else if(!next&&!error)error=warning?warning:"compatibility_prepare_failed";
 else if(next&&(!eq(actual,str(target,"path"))||!compat_target_current(s,host,target)))
  error="compatibility_candidate_identity_changed";
 if(!error){
  const char *review_error=NULL;
  J *current=compat_build_plan(s,host,request,&review_error);
  if(!current||!eq(review,str(current,"review")))error=review_error?review_error:"compatibility_switch_plan_changed";
  json_object_put(current);
 }
 if(!error&&profile&&!compat_profile_matches(s,profile,transition,json_object_get_int64(get(plan,"rollback"))))
  error="compatibility_profile_changed";
 if(compat_cancelled(hooks))error="cancelled";
 J *response=NULL;
 if(error){
  if(!compat_transition_receipt(s,transition,"preparing",eq(error,"cancelled")?"cancelled":"failed",error))
   error="compatibility_switch_receipt_unavailable";
  response=fail(error);
 }else if(!(retain_profile=compat_begin_switch(s,transition,plan))){
  const char *failure="compatibility_storage_checkpoint_failed";
  if(!compat_transition_receipt(s,transition,"preparing","failed",failure))
   failure="compatibility_switch_receipt_unavailable";
  response=fail(failure);
 }else if(!stop_dsh_environment(s,host)){
  compat_transition_unknown(s,transition,"switching","environment_shutdown_receipt_unknown");
  response=fail("compatibility_transition_unknown");
 }else if(!compat_transition_receipt(s,transition,"switching","stopped","")){
  compat_transition_unknown(s,transition,"switching","compatibility_shutdown_receipt_unavailable");
  response=fail("compatibility_transition_unknown");
 }else if(!compat_commit_switch(s,transition,plan)){
  compat_transition_unknown(s,transition,"stopped","compatibility_publication_receipt_unavailable");
  response=fail("compatibility_transition_unknown");
 }else{
  host->dsh=next;next=NULL;
  free(host->node);host->node=actual;actual=NULL;
  host->managed_assets=managed_root;managed_root=NULL;
  compat_prepare_script_image(host,target);
  response=environment(s);
 }
 dc_worker_close(next);
 if(created&&!retain_profile)nftw(next_home,compat_profile_remove_entry,16,FTW_DEPTH|FTW_PHYS|FTW_MOUNT);
 free(actual);free(warning);free(managed_root);json_object_put(plan);
 return response;
}

static J *compat_transition_history(dc_store *s,extension_state *host){
 J *rows=json_object_new_array(),*active=compat_live_identity(s,host);
 if(!rows){json_object_put(active);return fail("storage_error");}
 sqlite3_stmt *q=prep(s,
  "SELECT id,plan,state,error,started,finished,stopped FROM compatibility_engine_transitions ORDER BY id DESC LIMIT 30");
 int rc=SQLITE_ERROR,rollback=dc_worker_alive(host->dsh)&&active&&compat_target_current(s,host,active);
 while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
  const char *state=(const char*)sqlite3_column_text(q,2);
  J *plan=dunlin_json_parse((const char*)sqlite3_column_text(q,1),(size_t)sqlite3_column_bytes(q,1));
  J *row=json_object_new_object();
  if(!row||!plan){json_object_put(row);json_object_put(plan);break;}
  compat_integer(row,"id",sqlite3_column_int64(q,0));
  json_object_object_add(row,"plan",plan);
  compat_text(row,"state",state);compat_text(row,"error",(const char*)sqlite3_column_text(q,3));
  compat_integer(row,"started",sqlite3_column_int64(q,4));
  compat_integer(row,"finished",sqlite3_column_int64(q,5));
  json_object_object_add(row,"oldStopped",json_object_new_boolean(sqlite3_column_type(q,6)!=SQLITE_NULL));
  J *storage=get(plan,"clientStorage");
  int published=eq(state,"published"),available=rollback&&published&&active&&
     json_object_equal(active,get(plan,"target"))&&compat_target_current(s,host,get(plan,"current"))&&
     compat_assets_eligible(s,get(plan,"current"))&&
     (!storage||compat_storage_snapshot_matches(s,sqlite3_column_int64(q,0),storage))&&
     (!host->prepare_profile||compat_rollback_profile(s,sqlite3_column_int64(q,0),compat_active_profile(s))>=0);
  json_object_object_add(row,"rollbackAvailable",json_object_new_boolean(available));
  if(published||eq(state,"unknown"))rollback=0;
  json_object_array_add(rows,row);
 }
 sqlite3_finalize(q);json_object_put(active);
 if(rc==SQLITE_DONE)return reply(1,NULL,rows);
 json_object_put(rows);return fail("compatibility_transition_history_unavailable");
}
