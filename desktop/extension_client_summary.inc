/* 只读连接与写宿主共用同一份持久化摘要。摘要不证明正在运行，
 * 不能用它代替执行前的包校验、活动实例检查或宿主授权。 */
static J *client_saved_summary(dc_store *s,J *r){
 const char *source=str(r,"source"),*package=str(r,"package"),*version=str(r,"version"),*digest=str(r,"digest");
 if(!id(source)||!id(package)||!id(version)||!client_data_digest(digest))return fail("invalid_extension_reference");
 if(json_object_object_get_ex(r,"instance",NULL)){
  char identity[65];package_identity(source,package,identity);
  extension_state *e=state(s);
  J *active=e?get(e->active,identity):NULL;
  if(!eq(str(active,"version"),version)||!eq(str(active,"instance"),str(r,"instance"))||
     !eq(str(active,"host"),"node-dsh")||!dc_worker_alive(e->dsh))
   return fail("stale_workbench_owner");
 }
 sqlite3_stmt *q=prep(s,
  "SELECT v.manifest,p.value FROM extension_versions v"
  " JOIN extension_bindings b ON b.source=v.source AND b.package=v.package AND b.version=v.version"
  " LEFT JOIN extension_presentations p ON p.source=v.source AND p.package=v.package"
  " AND p.version=v.version AND p.digest=v.digest"
  " WHERE v.source=? AND v.package=? AND v.version=? AND v.digest=? AND b.enabled=1"
  " AND v.quarantined=0 AND NOT " FAULT_VERSION_BLOCKED("v"));
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);bind(q,4,digest);}
 int rc=q?sqlite3_step(q):SQLITE_ERROR;
 if(rc!=SQLITE_ROW){
  sqlite3_finalize(q);
  return fail(rc==SQLITE_DONE?"extension_client_unavailable":"storage_error");
 }
 J *manifest=dunlin_json_parse((const char*)sqlite3_column_text(q,0),(size_t)sqlite3_column_bytes(q,0));
 int published=sqlite3_column_type(q,1)!=SQLITE_NULL;
 J *style=published?dunlin_json_parse((const char*)sqlite3_column_text(q,1),(size_t)sqlite3_column_bytes(q,1)):NULL;
 sqlite3_finalize(q);
 J *client=get(manifest,"client"),*slots=get(client,"slots"),*saved=NULL,*out=NULL;
 const char *error="extension_client_unavailable";
 if(!client||!client_manifest_valid(manifest)||!eq(str(manifest,"version"),version)||
    !eq(str(manifest,"packageId"),package))goto done;
 char storage_hash[65],style_hash[65]="";
 error=client_data_read(s,source,package,digest,manifest,&saved);
 if(error)goto done;
 if(!client_value_hash(saved,storage_hash)){error="extension_client_data_unavailable";goto done;}
 if(published&&(!presentation_valid(style)||!client_value_hash(style,style_hash))){
  error="invalid_saved_presentation";goto done;
 }
 int browser=0,managed=0;
 for(size_t i=0;i<json_object_array_length(slots);i++){
  const char *slot=json_object_get_string(json_object_array_get_idx(slots,i));
  if(eq(slot,"dunlin.workbench")||eq(slot,"shell.overlay"))browser=1;
  else managed=1;
 }
 out=json_object_new_object();
 J *storage=json_object_new_object(),*presentation=json_object_new_object();
 if(!out||!storage||!presentation){
  json_object_put(storage);json_object_put(presentation);error="out_of_memory";goto done;
 }
 json_object_object_add(out,"slots",json_object_get(slots));
 json_object_object_add(out,"storage",storage);
 json_object_object_add(out,"presentation",presentation);
 json_object_object_add(storage,"browserStorage",json_object_new_boolean(browser));
 json_object_object_add(storage,"managedStorage",json_object_new_boolean(managed));
 json_object_object_add(storage,"scope",json_object_new_string(str(manifest,"clientDataSchema")?"schema":"digest"));
 json_object_object_add(storage,"hash",json_object_new_string(storage_hash));
 json_object_object_add(storage,"items",json_object_new_int(json_object_object_length(saved)));
 json_object_object_add(storage,"bytes",json_object_new_int64((int64_t)strlen(json_object_to_json_string_ext(saved,JSON_C_TO_STRING_PLAIN))));
 json_object_object_add(presentation,"published",json_object_new_boolean(published));
 if(published){
  json_object_object_add(presentation,"hash",json_object_new_string(style_hash));
  json_object_object_add(presentation,"glow",json_object_get(get(style,"glow")));
  json_object_object_add(presentation,"glass",json_object_get(get(style,"glass")));
  json_object_object_add(presentation,"selectedBytes",json_object_new_int(json_object_get_string_len(get(style,"selectedCSS"))));
  json_object_object_add(presentation,"globalBytes",json_object_new_int(json_object_get_string_len(get(style,"globalCSS"))));
 }
done:
 json_object_put(manifest);json_object_put(style);json_object_put(saved);
 if(error){json_object_put(out);return fail(error);}
 return reply(1,NULL,out);
}
