typedef struct {
 J *entry,*version;
 catalog_archive archive;
} catalog_package_stage;
enum { CATALOG_BATCH_TRANSFER_BYTES=96*1024*1024 };

static int append_package(J *array,const char *package){
 J *value=json_object_new_string(package);
 if(value&&!json_object_array_add(array,value))return 1;
 json_object_put(value);
 return 0;
}

/* Remember only cache entries absent before this transaction. A regular
 * rollback removes them while it still holds the SQLite writer lease. */
static int track_new_blobs(dc_store *s,J *digests,J *new_blobs){
 for(size_t i=0;i<json_object_array_length(digests);i++){
  const char *hash=json_object_get_string(json_object_array_get_idx(digests,i));
  if(!hex(hash,64))return 0;
  if(get(new_blobs,hash))continue;
  char path[PATH_MAX];
  if(snprintf(path,sizeof path,"%s/skill-blobs/%s",s->directory,hash)>=(int)sizeof path)return 0;
  struct stat st;
  if(!lstat(path,&st))continue;
  if(errno!=ENOENT||json_object_object_add(new_blobs,hash,json_object_new_boolean(1)))return 0;
 }
 return 1;
}

static void remove_new_blobs(dc_store *s,J *new_blobs){
 char path[PATH_MAX];
 if(snprintf(path,sizeof path,"%s/skill-blobs",s->directory)>=(int)sizeof path)return;
 int dir=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(dir<0)return;
 json_object_object_foreach(new_blobs,hash,unused){
  (void)unused;
  struct stat st;
  if(!fstatat(dir,hash,&st,AT_SYMLINK_NOFOLLOW)&&S_ISREG(st.st_mode)&&st.st_uid==geteuid())
   unlinkat(dir,hash,0);
 }
 fsync(dir);
 close(dir);
}

static const char *initialize_batch(dc_store *s,char batch[PATH_MAX]){
 char parent[PATH_MAX];
 const char *error=catalog_staging(s,parent,1);
 if(error)return error;
 if(snprintf(batch,PATH_MAX,"%s/batch-XXXXXX",parent)>=PATH_MAX||!mkdtemp(batch)){
  batch[0]=0;
  return "staging_unavailable";
 }
 int dir=open(batch,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(dir<0)return "staging_unavailable";
 int ok=write_file(dir,batch_marker_name,batch_marker_content,sizeof batch_marker_content-1);
 close(dir);
 return ok&&sync_catalog_directory(parent)?NULL:"staging_unavailable";
}

static const char *stage_reviewed_packages(dc_store *s,J *snapshot,J *review,const dc_hooks *hooks,
                                           catalog_package_stage *stages,char batch[PATH_MAX],size_t *failed,
                                           const catalog_download_checkpoint *checkpoint){
 J *items=get(review,"items"),*installed=get(review,"installed");
 size_t count=json_object_array_length(items),remaining=CATALOG_BATCH_TRANSFER_BYTES;
 for(size_t i=0;i<count;i++){
  *failed=i;
  J *item=json_object_array_get_idx(items,i);
  stages[i].version=catalog_find_version(snapshot,str(item,"package"),str(item,"version"),&stages[i].entry);
  if(!stages[i].version)return "catalog_plan_changed";
  if(eq(str(stages[i].entry,"kind"),"engine-assets"))return "engine_assets_require_separate_install";
 }
 for(size_t i=0;i<count;i++){
  *failed=i;
  if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return "cancelled";
  J *item=json_object_array_get_idx(items,i);
  if(includes(installed,str(item,"package")))continue;
  if(!*batch){
   const char *error=initialize_batch(s,batch);
   if(error)return error;
  }
  const char *error=prepare_archive(s,stages[i].entry,stages[i].version,NULL,batch,hooks,&stages[i].archive,
                                    &remaining,checkpoint);
  if(error)return error;
 }
 return NULL;
}

static const char *publish_reviewed_packages(dc_store *s,J *request,const char *expected,J *original,
                                             catalog_package_stage *stages,J *output,const dc_hooks *hooks,
                                             size_t *failed,int *preserve){
 const char *id=str(request,"source"),*error=source_config_sync(s);
 if(error)return error;
 if(hooks&&hooks->cancelled&&hooks->cancelled(hooks->user))return "cancelled";
 if(!sql(s,"BEGIN IMMEDIATE"))return "storage_error";
 J *fresh=dependency_review_locked(s,request,NULL),*review=get(fresh,"data");
 J *new_blobs=json_object_new_object();
 if(!new_blobs)error="storage_error";
 else if(!json_object_get_boolean(get(fresh,"ok"))||!eq(str(review,"planDigest"),expected))
  error=eq(str(fresh,"error"),"storage_error")?"storage_error":"catalog_plan_changed";
 J *items=get(original,"items"),*known=get(review,"installed");
 for(size_t i=0;!error&&i<json_object_array_length(items);i++){
  *failed=i;
  J *item=json_object_array_get_idx(items,i);
  const char *package=str(item,"package");
  if(includes(known,package)){
   if(!append_package(get(output,"reused"),package))error="storage_error";
   continue;
  }
  catalog_package_stage *stage=&stages[i];
  if(!*stage->archive.path){error="catalog_install_state_changed";break;}
  if(stage->archive.digests&&!track_new_blobs(s,stage->archive.digests,new_blobs)){error="storage_error";break;}
  error=publish_archive(s,id,stage->entry,stage->version,&stage->archive,1);
  if(!error&&!append_package(get(output,"installed"),package))error="storage_error";
 }
 if(!error&&!sql(s,"COMMIT"))error="storage_error";
 if(error){
  if(!sqlite3_get_autocommit(s->db)){
   if(new_blobs)remove_new_blobs(s,new_blobs);
   sql(s,"ROLLBACK");
  }else{
   /* An I/O failure may have ended the transaction. Trust registered paths
    * on the next owner start before reclaiming any uncertain files. */
   *preserve=1;
   error="catalog_install_state_unknown";
  }
 }
 json_object_put(new_blobs);
 json_object_put(fresh);
 return error;
}

static J *batch_error(const char *error,J *items,size_t failed){
 J *detail=NULL;
 if(failed<json_object_array_length(items)){
  J *item=json_object_array_get_idx(items,failed);
  detail=json_object_new_object();
  if(detail){
   review_text(detail,"package",str(item,"package"));
   review_text(detail,"version",str(item,"version"));
  }
 }
 return reply(0,error,detail);
}

static J *install_plan(dc_store *s,J *request,const dc_hooks *hooks){
 const char *expected=str(request,"planDigest");
 if(!hex(expected,64))return fail("invalid_catalog_plan_digest");
 J *snapshot=NULL,*initial=dependency_review(s,request,&snapshot);
 if(!json_object_get_boolean(get(initial,"ok"))){json_object_put(snapshot);return initial;}
 J *review=get(initial,"data"),*items=get(review,"items");
 const char *error="catalog_plan_changed";
 J *output=NULL,*result;
 void *extension_scope=NULL;
 catalog_package_stage *stages=NULL;
 char batch[PATH_MAX]="";
 size_t failed=SIZE_MAX,count=json_object_array_length(items);
 int preserve=0;
 catalog_download_checkpoint checkpoint={.fd=-1,.plan=expected};
 if(!eq(str(review,"planDigest"),expected))goto done;
 error="storage_error";
 output=json_object_new_object();
 J *completed=json_object_new_array(),*reused=json_object_new_array();
 stages=calloc(count,sizeof *stages);
 if(!output||!completed||!reused||!stages){json_object_put(completed);json_object_put(reused);goto done;}
 review_text(output,"planDigest",expected);
 json_object_object_add(output,"installed",completed);
 json_object_object_add(output,"reused",reused);
 checkpoint.fd=open_checkpoint(s,expected);
 error=stage_reviewed_packages(s,snapshot,review,hooks,stages,batch,&failed,&checkpoint);
 if(!error){
  failed=SIZE_MAX;
  extension_scope=dc_extensions_scope_enter(s);
  error=extension_scope?publish_reviewed_packages(s,request,expected,review,stages,output,hooks,&failed,&preserve):
                        "extension_state_unavailable";
 }
done:
 result=error?batch_error(error,items,failed):reply(1,NULL,json_object_get(output));
 for(size_t i=0;stages&&i<count;i++){
  if(preserve)stages[i].archive.keep=1;
  if(error&&!preserve&&stages[i].archive.extension_path)dc_package_collect(s,stages[i].archive.extension_path);
  dispose_catalog_archive(&stages[i].archive,!error||preserve);
 }
 if(*batch&&!preserve){
  int kept=0;
  if(!error)for(size_t i=0;i<count;i++)kept|=stages[i].archive.keep;
  if(!kept)remove_staging(batch);
 }
 if(checkpoint.fd>=0){
  if(!eq(error,"package_download_failed"))prune_checkpoint(checkpoint.fd,NULL);
  close(checkpoint.fd);
 }
 dc_extensions_scope_leave(extension_scope);
 free(stages);
 json_object_put(output);
 json_object_put(snapshot);
 json_object_put(initial);
 return result;
}
