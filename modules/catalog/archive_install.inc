typedef struct {
 char path[PATH_MAX];
 J *manifest,*digests;
 char *manifest_wire,*extension_path;
 int keep;
} catalog_archive;

static const char batch_marker_name[]=".dunlin-catalog-batch";
static const char batch_marker_content[]="dunlin.catalog.batch.v1\n";

static int sync_catalog_directory(const char *path){
 int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)return 0;
 int ok=fsync(fd)==0;
 close(fd);
 return ok;
}

static const char *catalog_staging(dc_store *s,char path[PATH_MAX],int create){
 if(snprintf(path,PATH_MAX,"%s/catalog-staging",s->directory)>=PATH_MAX)return "path_too_long";
 if(create){
  if(!mkdir(path,0700)){
   if(!sync_catalog_directory(s->directory))return "staging_unavailable";
  }else if(errno!=EEXIST)return "staging_unavailable";
 }
 struct stat st;
 if(lstat(path,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&077))return "staging_unavailable";
 return NULL;
}

static void remove_staging(const char *path){
 int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)return;
 clear_directory(fd);
 close(fd);
 rmdir(path);
}

static int remove_staging_at(int parent,const char *name){
 int fd=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)return errno==ENOENT;
 clear_directory(fd);
 close(fd);
 return unlinkat(parent,name,AT_REMOVEDIR)==0||errno==ENOENT;
}

static int staging_name(const char *name,const char *prefix){
 size_t length=strlen(prefix);
 return strlen(name)==length+6&&!strncmp(name,prefix,length)&&
    strspn(name+length,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==6;
}

static int has_batch_marker(int dir){
 int marker=openat(dir,batch_marker_name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
 if(marker<0)return 0;
 struct stat st;
 char contents[sizeof batch_marker_content];
 int valid=!fstat(marker,&st)&&S_ISREG(st.st_mode)&&st.st_uid==geteuid()&&st.st_size==(off_t)sizeof contents-1&&
   read(marker,contents,sizeof contents)==(ssize_t)sizeof contents-1&&
   !memcmp(contents,batch_marker_content,sizeof contents-1);
 close(marker);
 return valid;
}

static int owned_batch(int parent,const char *name){
 int dir=openat(parent,name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(dir<0)return 0;
 int owned=has_batch_marker(dir);
 close(dir);
 return owned;
}

static int catalog_batch_referenced(dc_store *s,const char *path){
 char from[PATH_MAX],through[PATH_MAX];
 size_t length=strlen(path);
 if(length>=sizeof from-2)return -1;
 memcpy(from,path,length);from[length]='/';from[length+1]=0;
 memcpy(through,path,length);through[length]='0';through[length+1]=0;
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM catalog_packages WHERE path>=? AND path<? LIMIT 1");
 if(!q)return -1;
 db_bind(q,1,from);db_bind(q,2,through);
 int status=sqlite3_step(q);
 sqlite3_finalize(q);
 return status==SQLITE_ROW?1:status==SQLITE_DONE?0:-1;
}

/* Only owner startup reclaims interrupted batches. The published package
 * paths protect groups still referenced by the registry. */
static void recover_catalog_batches(dc_store *s){
 char parent[PATH_MAX];
 if(catalog_staging(s,parent,0))return;
 int fd=open(parent,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)return;
 DIR *folder=fdopendir(fd);
 if(!folder){close(fd);return;}
 struct dirent *entry;
 while((entry=readdir(folder))){
  if(!staging_name(entry->d_name,"batch-")||!owned_batch(dirfd(folder),entry->d_name))continue;
  char path[PATH_MAX];
  if(snprintf(path,sizeof path,"%s/%s",parent,entry->d_name)>=(int)sizeof path)continue;
  if(catalog_batch_referenced(s,path)==0)remove_staging_at(dirfd(folder),entry->d_name);
 }
 closedir(folder);
}

int dc_catalog_collect_archive(dc_store *s,const char *path){
 char parent[PATH_MAX],batch[PATH_MAX]="",owner[13]="";
 if(!path||catalog_staging(s,parent,0))return 0;
 size_t length=strlen(parent);
 if(strncmp(parent,path,length)||path[length]!='/')return 0;
 const char *name=path+length+1,*separator=strchr(name,'/');
 if(separator){
  if(separator-name!=12||!staging_name(separator+1,"package-"))return 0;
  memcpy(owner,name,12);owner[12]=0;
  if(!staging_name(owner,"batch-")||snprintf(batch,sizeof batch,"%s/%s",parent,owner)>=(int)sizeof batch)return 0;
 }else if(!staging_name(name,"package-"))return 0;

 sqlite3_stmt *q=prep(s,"SELECT 1 FROM catalog_packages WHERE path=? LIMIT 1");
 if(!q)return 0;
 db_bind(q,1,path);
 int state=sqlite3_step(q);
 sqlite3_finalize(q);
 if(state!=SQLITE_DONE)return state==SQLITE_ROW;
 int dir=open(parent,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(dir<0)return errno==ENOENT;
 int cleaned=0;
 if(!separator)cleaned=remove_staging_at(dir,name);
 else{
  int batch_fd=openat(dir,owner,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
  if(batch_fd>=0){
   cleaned=has_batch_marker(batch_fd)&&remove_staging_at(batch_fd,separator+1);
   close(batch_fd);
   if(cleaned&&catalog_batch_referenced(s,batch)==0)cleaned=remove_staging_at(dir,owner);
  }else cleaned=errno==ENOENT;
 }
 close(dir);
 return cleaned;
}

static void dispose_catalog_archive(catalog_archive *archive,int committed){
 if(*archive->path&&(!committed||!archive->keep))remove_staging(archive->path);
 json_object_put(archive->manifest);
 json_object_put(archive->digests);
 free(archive->manifest_wire);
 free(archive->extension_path);
}

static int valid_archive_manifest(J *entry,J *version,J *archive,J *manifest,const char *manifest_wire){
 char digest[65];
 dc_sha256(manifest_wire,strlen(manifest_wire),digest);
 if(!eq(digest,str(version,"manifestDigest"))||!eq(str(archive,"protocol"),"dunlin.files")||
    json_object_get_int(get(archive,"major"))!=1||!eq(str(manifest,"packageId"),str(entry,"packageId"))||
    !eq(str(manifest,"version"),str(version,"version"))||!eq(str(manifest,"kind"),str(entry,"kind"))||
    !list(archive,"files",128))return 0;
 const char *keys[]={"engines","capabilities","platforms","architectures","dependencies"};
 for(size_t i=0;i<sizeof keys/sizeof *keys;i++){
  if(!json_object_equal(get(manifest,keys[i]),get(version,keys[i])))return 0;
 }
 return 1;
}

static int extract_archive(const char *path,J *files){
 int dir=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(dir<0)return 0;
 size_t total=0;
 int ok=1;
 for(size_t i=0;ok&&i<json_object_array_length(files);i++){
  J *file=json_object_array_get_idx(files,i);
  const char *name=str(file,"path");
  size_t length=0;
  char *data=base64(file,"data",1048576,&length);
  if(!data&&eq(str(file,"data"),""))data=strdup("");
  char digest[65];
  if(data)dc_sha256(data,length,digest);
  ok=path_ok(name)&&data&&total+length<=8388608&&eq(digest,str(file,"digest"))&&write_file(dir,name,data,length);
  free(data);
  total+=length;
 }
 if(fsync(dir))ok=0;
 close(dir);
 return ok;
}

typedef struct {
 int fd;
 const char *plan;
} catalog_download_checkpoint;

static const char checkpoint_pending[]=".pending";

/* One checkpoint per identity. Its lock serializes cache changes without
 * extending the registry transaction over network transfers. */
static int prune_checkpoint(int fd,const char *keep_plan){
 int scan=openat(fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
 if(scan<0)return 0;
 DIR *directory=fdopendir(scan);
 if(!directory){close(scan);return 0;}
 int ok=1;
 for(;;){
  errno=0;
  struct dirent *entry=readdir(directory);
  if(!entry){if(errno)ok=0;break;}
  const char *name=entry->d_name;
  int archive=strspn(name,"0123456789abcdef")==64&&name[64]=='-'&&
   strspn(name+65,"0123456789abcdef")==64&&(!name[129]||eq(name+129,".part"));
  if(!eq(name,checkpoint_pending)&&(!archive||(keep_plan&&!strncmp(name,keep_plan,64))))continue;
  if(unlinkat(fd,name,0)&&errno!=ENOENT)ok=0;
 }
 closedir(directory);
 return fsync(fd)==0&&ok;
}

static int open_checkpoint(dc_store *s,const char *plan){
 char path[PATH_MAX];
 if(snprintf(path,sizeof path,"%s/catalog-downloads",s->directory)>=(int)sizeof path)return -1;
 if(!mkdir(path,0700)){
  if(!sync_catalog_directory(s->directory))return -1;
 }else if(errno!=EEXIST)return -1;
 int fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)return -1;
 struct stat st;
 if(fstat(fd,&st)||st.st_uid!=geteuid()||(st.st_mode&077)||
    flock(fd,LOCK_EX|LOCK_NB)||!prune_checkpoint(fd,plan)){
  close(fd);
  return -1;
 }
 return fd;
}

static char *read_checkpoint(int dir,const char *name,size_t limit,size_t *size){
 int fd=openat(dir,name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
 if(fd<0)return NULL;
 struct stat st;
 char *bytes=NULL;
 size_t length=0,used=0;
 if(!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_uid==geteuid()&&
    st.st_size>0&&(uintmax_t)st.st_size<=limit){
  length=(size_t)st.st_size;
  bytes=malloc(length);
 }
 while(bytes&&used<length){
  ssize_t n=read(fd,bytes+used,length-used);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)break;
  used+=(size_t)n;
 }
 char extra;
 int complete=bytes&&used==length&&read(fd,&extra,1)==0;
 close(fd);
 if(complete){*size=length;return bytes;}
 free(bytes);
 return NULL;
}

static int load_checkpoint(int dir,const char *name,const char *expected,transfer *download){
 size_t length=0;
 char *bytes=read_checkpoint(dir,name,download->limit,&length);
 if(!bytes)return 0;
 char digest[65];
 dc_sha256(bytes,length,digest);
 if(!eq(digest,expected)){free(bytes);return 0;}
 download->bytes=bytes;
 download->used=length;
 return 1;
}

static void save_checkpoint(int fd,const char *name,const char *bytes,size_t length){
 if(write_file(fd,checkpoint_pending,bytes,length)&&!renameat(fd,checkpoint_pending,fd,name))
  fsync(fd);
 else
  unlinkat(fd,checkpoint_pending,0);
}

typedef struct {
 char *bytes;
 size_t offset,total;
 char etag[256];
} catalog_partial_archive;

static int strong_archive_tag(const char *value){
 size_t n=strlen(value);
 if(n<2||value[0]!='"'||value[n-1]!='"')return 0;
 for(size_t i=1;i<n-1;i++)if(value[i]<0x21||value[i]=='"'||value[i]>=0x7f)return 0;
 return 1;
}

static size_t bounded_archive_length(const char *value,size_t limit){
 if(!*value||value[strspn(value,"0123456789")])return 0;
 errno=0;
 unsigned long long n=strtoull(value,NULL,10);
 return errno||n>limit?0:(size_t)n;
}

/* The atomic record binds a prefix to one strong validator and total.
 * Its bytes are untrusted until the assembled archive passes signed SHA-256. */
static void load_partial_archive(int dir,const char *name,size_t limit,catalog_partial_archive *prefix){
 size_t length=0;
 char *data=read_checkpoint(dir,name,limit+288,&length);
 if(!data)return;
 char *tag_end=memchr(data,'\n',length);
 char *length_end=tag_end?memchr(tag_end+1,'\n',length-(size_t)(tag_end+1-data)):NULL;
 if(tag_end&&length_end&&tag_end-data<(ptrdiff_t)sizeof prefix->etag&&
    !memchr(data,0,(size_t)(length_end-data))){
  *tag_end=*length_end=0;
  size_t total=bounded_archive_length(tag_end+1,limit),offset=length-(size_t)(length_end+1-data);
  if(offset&&offset<=total&&strong_archive_tag(data)){
   memcpy(prefix->etag,data,(size_t)(tag_end+1-data));
   prefix->offset=offset;
   prefix->total=total;
   memmove(data,length_end+1,offset);
   prefix->bytes=data;
   return;
  }
 }
 free(data);
}

static int archive_transfer_interrupted(CURLcode code){
 return code==CURLE_PARTIAL_FILE||code==CURLE_RECV_ERROR||code==CURLE_OPERATION_TIMEDOUT;
}

static int suffix_matches(const catalog_range_response *response,const catalog_partial_archive *prefix,size_t received){
 char range[96];
 snprintf(range,sizeof range,"bytes %zu-%zu/%zu",prefix->offset,prefix->total-1,prefix->total);
 size_t suffix=prefix->total-prefix->offset;
 return !response->invalid&&eq(response->etag,prefix->etag)&&eq(response->content_range,range)&&
  received<=suffix&&(!*response->length||bounded_archive_length(response->length,suffix)==suffix);
}

typedef struct {
 int dir,fd,started,published;
 const char *name;
 const catalog_partial_archive *prefix;
 size_t limit,total,used;
} catalog_archive_stream;

static void checkpoint_archive_chunk(void *context,const catalog_range_response *response,
                                     const char *bytes,size_t length){
 catalog_archive_stream *stream=context;
 if(!stream->started){
  stream->started=1;
  const catalog_partial_archive *prefix=stream->prefix;
  size_t prior=0,total=0;
  if(response->status==206&&prefix->bytes&&suffix_matches(response,prefix,length)){
   prior=prefix->offset;
   total=prefix->total;
  }else if(response->status==200&&!response->invalid&&!*response->content_range&&strong_archive_tag(response->etag)){
   total=bounded_archive_length(response->length,stream->limit);
  }
  if(!total||length>total-prior)return;
  int fd=openat(stream->dir,checkpoint_pending,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
  if(fd<0)return;
  char header[288];
  int n=snprintf(header,sizeof header,"%s\n%zu\n",response->etag,total);
  if(n<=0||(size_t)n>=sizeof header||!write_catalog_bytes(fd,header,(size_t)n)||
     !write_catalog_bytes(fd,prefix->bytes,prior)||!write_catalog_bytes(fd,bytes,length)||
     renameat(stream->dir,checkpoint_pending,stream->dir,stream->name)){
   close(fd);
   unlinkat(stream->dir,checkpoint_pending,0);
   return;
  }
  /* Atomic first publication, then append without rewriting the known prefix.
   * The recoverable offset is the number of bytes visible after abrupt process exit. */
  stream->fd=fd;
  stream->published=1;
  stream->total=total;
  stream->used=prior+length;
  return;
 }
 if(stream->fd<0)return;
 if(length<=stream->total-stream->used&&write_catalog_bytes(stream->fd,bytes,length)){
  stream->used+=length;
 }else{
  close(stream->fd);
  stream->fd=-1;
 }
}

static int fetch_archive_stream(const char *url,int dir,const char *partial,
                                const catalog_partial_archive *prefix,
                                transfer *download,catalog_range_response *response,long *status){
 catalog_archive_stream stream={.dir=dir,.fd=-1,.name=partial,.prefix=prefix,.limit=download->limit};
 *response=(catalog_range_response){.result=CURLE_FAILED_INIT,.if_range=prefix->bytes?prefix->etag:NULL,
  .offset=prefix->offset,.checkpoint=checkpoint_archive_chunk,.stream=&stream};
 *status=0;
 download->range=response;
 int ok=fetch(url,NULL,download,status);
 download->range=NULL;
 if(stream.fd>=0){
  fsync(stream.fd);
  close(stream.fd);
 }
 if(stream.published)fsync(dir);
 if(*status==200&&!ok&&(!stream.published||!archive_transfer_interrupted(response->result)))
  unlinkat(dir,partial,0);
 return ok;
}

static int download_checkpoint_archive(const char *url,int dir,const char *partial,transfer *download){
 long status=0;
 if(dir<0)return fetch(url,NULL,download,&status)&&status==200&&download->bytes;
 catalog_partial_archive prefix={0};
 load_partial_archive(dir,partial,download->limit,&prefix);
 if(prefix.bytes&&prefix.offset==prefix.total){
  download->bytes=prefix.bytes;
  download->used=prefix.offset;
  return 1;
 }
 catalog_range_response response;
 int ok=fetch_archive_stream(url,dir,partial,&prefix,download,&response,&status);
 if(prefix.bytes&&status==206&&suffix_matches(&response,&prefix,download->used)&&
    ((ok&&download->used==prefix.total-prefix.offset)||archive_transfer_interrupted(response.result))){
  if(ok){
   char *combined=realloc(prefix.bytes,prefix.offset+download->used);
   if(combined){
    memcpy(combined+prefix.offset,download->bytes,download->used);
    free(download->bytes);
    download->bytes=combined;
    download->used+=prefix.offset;
    prefix.bytes=NULL;
   }else ok=0;
  }
  free(prefix.bytes);
  return ok;
 }
 if(prefix.bytes&&(status==206||status==400||status==416)&&!progress(download,0,0,0,0)){
  unlinkat(dir,partial,0);
  free(download->bytes);
  download->bytes=NULL;
  download->used=0;
  const catalog_partial_archive empty={0};
  ok=fetch_archive_stream(url,dir,partial,&empty,download,&response,&status);
 }
 free(prefix.bytes);
 return ok&&status==200&&download->bytes;
}

static const char *prepare_archive(dc_store *s,J *entry,J *version,const char *provided,
                                   const char *batch,const dc_hooks *hooks,catalog_archive *stage,
                                   size_t *transfer_budget,const catalog_download_checkpoint *checkpoint){
 size_t limit=12582912;
 if(transfer_budget&&*transfer_budget<limit)limit=*transfer_budget;
 if(!limit)return "archive_exceeds_limit";
 transfer download={.limit=limit,.hooks=hooks};
 size_t length=0;
 const char *expected=str(version,"digest");
 int cache=checkpoint&&checkpoint->fd>=0&&hex(expected,64),recovered=0;
 char name[130],partial[135];
 if(cache){
  snprintf(name,sizeof name,"%s-%s",checkpoint->plan,expected);
  snprintf(partial,sizeof partial,"%s.part",name);
 }
 if(provided){
  length=strlen(provided);
  if(length>download.limit)return "archive_exceeds_limit";
 }else{
  if(progress(&download,0,0,0,0))return "cancelled";
  recovered=cache&&load_checkpoint(checkpoint->fd,name,expected,&download);
  if(!recovered&&!download_checkpoint_archive(str(get(version,"artifactSource"),"url"),
                                              cache?checkpoint->fd:-1,cache?partial:NULL,&download)){
   free(download.bytes);
   return progress(&download,0,0,0,0)?"cancelled":"package_download_failed";
  }
  provided=download.bytes;
  length=download.used;
 }
 if(transfer_budget)*transfer_budget-=length;
 if(!recovered){
  char digest[65];
  dc_sha256(provided,length,digest);
  if(!eq(digest,expected)){free(download.bytes);return "package_digest_mismatch";}
  if(cache){
   save_checkpoint(checkpoint->fd,name,provided,length);
   unlinkat(checkpoint->fd,partial,0);
  }
 }
 J *archive=dunlin_json_parse(provided,length);
 free(download.bytes);
 J *manifest=get(archive,"manifest");
 const char *wire=str(archive,"manifestJSON");
 J *exact=wire?dunlin_json_parse(wire,strlen(wire)):NULL;
 const char *error="manifest_bytes_missing_or_mismatch";
 if(!exact||!json_object_equal(exact,manifest))goto done;
 error="manifest_contract_mismatch";
 if(!valid_archive_manifest(entry,version,archive,manifest,wire))goto done;
 char parent[PATH_MAX];
 error=batch?NULL:catalog_staging(s,parent,1);
 if(error)goto done;
 if(snprintf(stage->path,sizeof stage->path,"%s/package-XXXXXX",batch?batch:parent)>=(int)sizeof stage->path||
    !mkdtemp(stage->path)){
  stage->path[0]=0;error="staging_unavailable";goto done;
 }
 if(!sync_catalog_directory(batch?batch:parent)){error="staging_unavailable";goto done;}
 error="unsafe_or_incomplete_archive";
 J *files=get(archive,"files");
 if(!extract_archive(stage->path,files))goto done;
 error="storage_error";
 stage->manifest_wire=strdup(wire);
 if(!stage->manifest_wire)goto done;
 stage->manifest=json_object_get(manifest);
 if(batch&&eq(str(entry,"kind"),"skill")){
  stage->digests=json_object_new_array();
  if(!stage->digests)goto done;
  for(size_t i=0;i<json_object_array_length(files);i++){
   J *hash=json_object_get(get(json_object_array_get_idx(files,i),"digest"));
   if(json_object_array_add(stage->digests,hash)){json_object_put(hash);goto done;}
  }
 }
 error=NULL;
done:
 json_object_put(exact);
 json_object_put(archive);
 return error;
}

static const char *publish_archive(dc_store *s,const char *id,J *entry,J *version,catalog_archive *stage,int batch){
 const char *package=str(entry,"packageId"),*number=str(version,"version"),*kind=str(entry,"kind");
 char source[160];
 snprintf(source,sizeof source,"catalog:%s",id);
 J *imported=eq(kind,"skill")?dc_skills_import_verified(s,stage->path,source,package,number):
             batch?dc_extension_import_catalog(s,source,stage->path,stage->manifest,&stage->extension_path):
                   dc_extension_import(s,source,stage->path,stage->manifest);
 int ok=json_object_get_boolean(get(imported,"ok"));
 json_object_put(imported);
 if(!ok)return "package_archive_import_failed";
 sqlite3_stmt *q=prep(s,"INSERT INTO catalog_packages(source,package,version,digest,kind,manifest,path)"
  " VALUES(?,?,?,?,?,?,?) ON CONFLICT(source,package,version) DO NOTHING");
 if(q){
  db_bind(q,1,id);db_bind(q,2,package);db_bind(q,3,number);db_bind(q,4,str(version,"digest"));
  db_bind(q,5,kind);db_bind(q,6,stage->manifest_wire);db_bind(q,7,stage->path);
 }
 if(!step(q))return "storage_error";
 stage->keep=sqlite3_changes(s->db)>0;
 return NULL;
}

static J *install(dc_store *s,J *r,const dc_hooks *hooks){
 const char *id=str(r,"source"),*package=str(r,"package"),*version=str(r,"version");
 if(!ident(id)||!ident(package)||!text(version,128))return fail("invalid_package_reference");
 sqlite3_stmt *q=prep(s,"SELECT payload FROM catalog_sources WHERE id=? AND enabled=1");
 if(q)db_bind(q,1,id);
 const char *raw=q&&sqlite3_step(q)==SQLITE_ROW?(const char*)sqlite3_column_text(q,0):NULL;
 J *payload=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
 sqlite3_finalize(q);
 const char *error="catalog_missing_or_expired";
 if(!valid_payload(payload))goto done;
 J *entry=NULL,*chosen=catalog_find_version(payload,package,version,&entry);
 error="version_missing";if(!chosen)goto done;
 if(eq(str(entry,"kind"),"engine-assets")){
  json_object_put(payload);
  return install_engine_assets(s,r,hooks);
 }
 if(catalog_withdrawn(payload,package,version)){error="version_withdrawn";goto done;}
 error=compatibility(s,chosen,str(entry,"kind"));if(error)goto done;
 catalog_archive stage={0};
 error=prepare_archive(s,entry,chosen,str(r,"archive"),NULL,hooks,&stage,NULL,NULL);
 if(!error){
  void *scope=dc_extensions_scope_enter(s);
  if(!scope)error="extension_state_unavailable";
  else if(!sql(s,"BEGIN IMMEDIATE"))error="storage_error";
  else{
   error=publish_archive(s,id,entry,chosen,&stage,0);
   if(!error&&!sql(s,"COMMIT"))error="storage_error";
   if(error)sql(s,"ROLLBACK");
  }
  dc_extensions_scope_leave(scope);
 }
 dispose_catalog_archive(&stage,!error);
done:
 json_object_put(payload);
 return error?fail(error):reply(1,NULL,json_object_new_object());
}
