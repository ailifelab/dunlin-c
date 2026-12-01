/* Engine bundles use a bounded binary stream. The signed catalog binds the
 * whole artifact and the raw manifest. Member paths come only from that
 * manifest, and each path is created once in the private staging tree. */
enum { ENGINE_ARCHIVE_LIMIT=134217728, ENGINE_MANIFEST_LIMIT=4194304, ENGINE_FILE_LIMIT=67108864 };
static const char engine_archive_magic[]="DUNEAS1\n";

static int engine_archive_hash(FILE *file,char digest[65]){
 EVP_MD_CTX *ctx=EVP_MD_CTX_new();
 unsigned char block[65536], bytes[32];
 int ok=ctx&&!fseek(file,0,SEEK_SET)&&EVP_DigestInit_ex(ctx,EVP_sha256(),NULL)==1;
 size_t n;
 while(ok&&(n=fread(block,1,sizeof block,file)))
  ok=EVP_DigestUpdate(ctx,block,n)==1;
 unsigned count=0;
 ok=ok&&!ferror(file)&&EVP_DigestFinal_ex(ctx,bytes,&count)==1&&count==32;
 EVP_MD_CTX_free(ctx);
 if(ok){
  for(unsigned i=0;i<count;i++)snprintf(digest+i*2,3,"%02x",bytes[i]);
 }
 return ok&&!fseek(file,0,SEEK_SET);
}

static char *engine_archive_record(FILE *file,size_t limit,size_t *size){
 unsigned char length[4];
 if(fread(length,1,sizeof length,file)!=sizeof length)return NULL;
 size_t n=((uint32_t)length[0]<<24)|((uint32_t)length[1]<<16)|((uint32_t)length[2]<<8)|length[3];
 if(n>limit)return NULL;
 char *bytes=malloc(n+1);
 if(!bytes)return NULL;
 if(fread(bytes,1,n,file)!=n){free(bytes);return NULL;}
 bytes[n]=0;
 *size=n;
 return bytes;
}

static char *extract_engine_assets(FILE *file,int root,const char *expected,transfer *download){
 char magic[sizeof engine_archive_magic-1],hash[65];
 if(fread(magic,1,sizeof magic,file)!=sizeof magic||memcmp(magic,engine_archive_magic,sizeof magic))return NULL;
 size_t size;
 char *raw=engine_archive_record(file,ENGINE_MANIFEST_LIMIT,&size);
 if(!raw)return NULL;
 dc_sha256(raw,size,hash);
 J *manifest=eq(hash,expected)?dunlin_json_parse(raw,size):NULL;
 J *files=get(manifest,"files");
 int ok=eq(str(manifest,"protocol"),"dunlin.dsh.assets")&&hex(str(manifest,"commit"),40)&&
    list(manifest,"files",16384)&&json_object_array_length(files)>10&&write_file(root,"assets.json",raw,size);
 for(size_t i=0;ok&&i<json_object_array_length(files);i++){
  J *row=json_object_array_get_idx(files,i);
  const char *path=str(row,"path"),*digest=str(row,"sha256");
  J *executable=NULL;
  int has_mode=json_object_object_get_ex(row,"executable",&executable);
  ok=path_ok(path)&&hex(digest,64)&&(!has_mode||json_object_is_type(executable,json_type_boolean))&&
     !progress(download,0,0,0,0);
  char *bytes=ok?engine_archive_record(file,ENGINE_FILE_LIMIT,&size):NULL;
  if(bytes)dc_sha256(bytes,size,hash);
  mode_t mode=json_object_get_boolean(executable)?0700:0600;
  ok=bytes&&eq(hash,digest)&&write_file_mode(root,path,bytes,size,mode);
  free(bytes);
 }
 ok=ok&&fgetc(file)==EOF&&!ferror(file)&&!fsync(root);
 json_object_put(manifest);
 if(!ok){free(raw);raw=NULL;}
 return raw;
}

static J *engine_source_payload(dc_store *s,const char *id){
 sqlite3_stmt *q=prep(s,"SELECT payload FROM catalog_sources WHERE id=? AND enabled=1");
 if(q)db_bind(q,1,id);
 const char *raw=q&&sqlite3_step(q)==SQLITE_ROW?(const char*)sqlite3_column_text(q,0):NULL;
 J *payload=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
 sqlite3_finalize(q);
 return payload;
}

static int engine_release_withdrawn(dc_store *s,const char *source,const char *package,const char *version){
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM catalog_engine_withdrawals WHERE source=? AND package=? AND version=?");
 if(q){db_bind(q,1,source);db_bind(q,2,package);db_bind(q,3,version);}
 int refused=!q||sqlite3_step(q)!=SQLITE_DONE;
 sqlite3_finalize(q);
 return refused;
}

int dc_catalog_compatibility_assets_available(dc_store *s,const char *path){
 sqlite3_stmt *q=prep(s,"SELECT NOT EXISTS(SELECT 1 FROM catalog_packages WHERE kind='engine-assets' AND path=?1)"
   " OR EXISTS(SELECT 1 FROM catalog_packages p JOIN catalog_sources c ON c.id=p.source"
   " WHERE p.kind='engine-assets' AND p.path=?1 AND c.enabled=1 AND NOT EXISTS("
   " SELECT 1 FROM catalog_engine_withdrawals w WHERE w.source=p.source AND w.package=p.package AND w.version=p.version))");
 if(q)db_bind(q,1,path);
 int allowed=q&&sqlite3_step(q)==SQLITE_ROW&&sqlite3_column_int(q,0)==1;
 sqlite3_finalize(q);
 return allowed;
}

static int publish_engine_assets(dc_store *s,const char *source,const char *package,const char *version,
      J *metadata,const char *path,const char *manifest){
 sqlite3_stmt *q=prep(s,"INSERT INTO catalog_packages(source,package,version,digest,kind,manifest,path)"
      " VALUES(?,?,?,?,'engine-assets',?,?)");
 if(q){
  db_bind(q,1,source);db_bind(q,2,package);db_bind(q,3,version);db_bind(q,4,str(metadata,"digest"));
  db_bind(q,5,manifest);db_bind(q,6,path);
 }
 return step(q);
}

static J *install_engine_assets(dc_store *s,J *request,const dc_hooks *hooks){
 const char *source=str(request,"source"),*package=str(request,"package"),*version=str(request,"version");
 if(!ident(source)||!ident(package)||!text(version,128)||json_object_object_get_ex(request,"archive",NULL))
  return fail("invalid_engine_asset_reference");
 J *payload=engine_source_payload(s,source),*entry=NULL;
 const char *error="catalog_missing_or_expired";
 char batch[PATH_MAX]="",path[PATH_MAX],hash[65],*manifest=NULL;
 FILE *file=NULL;
 int dir=-1;
 void *scope=NULL;
 J *result=NULL;
 if(!valid_payload(payload))goto done;
 J *metadata=catalog_find_version(payload,package,version,&entry);
 error="engine_asset_version_missing";
 if(!metadata||!eq(str(entry,"kind"),"engine-assets"))goto done;
 const char *release=str(get(metadata,"engines"),"dsh");
 error="version_withdrawn";
 if(engine_release_withdrawn(s,source,package,version))goto done;
 error=compatibility(s,metadata,"engine-assets");
 if(error)goto done;
 transfer download={.limit=ENGINE_ARCHIVE_LIMIT,.archive_timeout_ms=120000,.hooks=hooks};
 error="cancelled";
 if(progress(&download,0,0,0,0))goto done;
 sqlite3_stmt *existing=prep(s,"SELECT path FROM catalog_packages WHERE kind='engine-assets' AND source=? AND package=? AND version=?");
 if(existing){db_bind(existing,1,source);db_bind(existing,2,package);db_bind(existing,3,version);}
 int state=existing?sqlite3_step(existing):SQLITE_ERROR;
 if(state==SQLITE_ROW){
  const char *old=(const char*)sqlite3_column_text(existing,0);
  error=dc_extensions_register_compatibility_release(s,old,str(metadata,"manifestDigest"),release)?
        NULL:"engine_asset_integrity_failed";
 }
 sqlite3_finalize(existing);
 if(state==SQLITE_ROW)goto respond;
 if(state!=SQLITE_DONE){error="storage_error";goto done;}

 error=initialize_batch(s,batch);
 if(error)goto done;
 error="staging_unavailable";
 if(snprintf(path,sizeof path,"%s/package-XXXXXX",batch)>=(int)sizeof path||!mkdtemp(path)||
    !sync_catalog_directory(batch))goto done;
 dir=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(dir<0)goto done;
 int fd=openat(dir,".download",O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
 if(fd<0)goto done;
 int unnamed=unlinkat(dir,".download",0)==0;
 file=fdopen(fd,"w+b");
 if(!file){close(fd);goto done;}
 if(!unnamed)goto done;
 download.file=file;
 long status=0;
 error="engine_asset_download_failed";
 if(!fetch(str(get(metadata,"artifactSource"),"url"),NULL,&download,&status)||status!=200||fflush(file)){
  if(progress(&download,0,0,0,0))error="cancelled";
  goto done;
 }
 error="engine_asset_digest_mismatch";
 if(!engine_archive_hash(file,hash)||!eq(hash,str(metadata,"digest")))goto done;
 manifest=extract_engine_assets(file,dir,str(metadata,"manifestDigest"),&download);
 error=progress(&download,0,0,0,0)?"cancelled":"invalid_engine_asset_archive";
 if(!manifest||eq(error,"cancelled"))goto done;
 scope=dc_extensions_scope_enter(s);
 error="storage_error";
 if(!scope||!sql(s,"BEGIN IMMEDIATE"))goto done;
 J *current=engine_source_payload(s,source);
 if(!valid_payload(current)||!json_object_equal(current,payload)||engine_release_withdrawn(s,source,package,version))
  error="catalog_changed_during_asset_download";
 else if(!dc_extensions_register_compatibility_release(s,path,str(metadata,"manifestDigest"),release))
  error="engine_asset_integrity_failed";
 else if(publish_engine_assets(s,source,package,version,metadata,path,manifest)&&sql(s,"COMMIT")){
  error=NULL;
  batch[0]=0; /* The catalog receipt owns the completed staging directory. */
 }
 json_object_put(current);
 if(error)sql(s,"ROLLBACK");
respond:
 if(!error){
  J *data=json_object_new_object();
  json_object_object_add(data,"assetDigest",json_object_get(get(metadata,"manifestDigest")));
  result=reply(1,NULL,data);
 }
done:
 dc_extensions_scope_leave(scope);
 if(file)fclose(file);
 if(dir>=0)close(dir);
 if(*batch)remove_staging(batch);
 free(manifest);
 json_object_put(payload);
 return result?result:fail(error?error:"storage_error");
}
