/* Trusted native host identity checks. No routing, model-selected principal,
 * vault access or changes to catalog epochs/leases. Included by reader.c. */
static char *identity_error_reply(const char *error){
 struct json_object *reply=json_object_new_object();if(!reply)return NULL;
 json_object_object_add(reply,"ok",json_object_new_boolean(0));
 json_object_object_add(reply,"error",json_object_new_string(error));
 char *out=strdup(json_object_to_json_string_ext(reply,JSON_C_TO_STRING_PLAIN));
 json_object_put(reply);return out;
}
const char *dc_identity_access_error(dc_store *s,const char *principal){
 if(!s||!principal||!*principal||strlen(principal)>64||
    strspn(principal,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")!=strlen(principal))
  return "identity_not_bound";
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(s->db,"SELECT value FROM knowledge_meta WHERE key='owner'",-1,&q,NULL)!=SQLITE_OK)
  return "identity_storage_error";
 int rc=sqlite3_step(q);const char *error=NULL;
 if(rc==SQLITE_DONE)error="identity_not_bound";
 else if(rc!=SQLITE_ROW)error="identity_storage_error";
 else{
  const char *owner=(const char*)sqlite3_column_text(q,0);
  if(!owner||strcmp(owner,principal)||sqlite3_column_bytes(q,0)!=(int)strlen(principal))
   error="identity_access_denied";
 }
 sqlite3_finalize(q);return error;
}
static struct json_object *identity_credential_check(dc_store *s,struct json_object *request){
 struct json_object *value=NULL;json_object_object_get_ex(request,"reference",&value);
 const char *reference=json_object_is_type(value,json_type_string)?json_object_get_string(value):NULL;
 int valid=reference&&*reference&&strlen(reference)<=256&&strlen(reference)==(size_t)json_object_get_string_len(value);
 /* References must belong to this bound store's committed registry before
  * the native host consults its vault. Unknown references are explicit denials,
  * not successful empty credentials. A trusted host still owns configuration. */
 sqlite3_stmt *q=NULL;int rc=SQLITE_ERROR;
 const char *query="SELECT 1 FROM knowledge_meta k,configuration_registry c,json_each(c.providers) p "
  "WHERE k.key='owner' AND length(k.value)>0 AND COALESCE(json_extract(p.value,'$.credentialID'),json_extract(p.value,'$.id'))=?1 "
  "UNION ALL SELECT 1 FROM knowledge_meta k,configuration_registry c,json_each(c.models) m "
  "WHERE k.key='owner' AND length(k.value)>0 AND COALESCE(json_extract(m.value,'$.credentialID'),json_extract(m.value,'$.providerID'),json_extract(m.value,'$.id'))=?1 LIMIT 1";
 if(valid&&sqlite3_prepare_v2(s->db,query,-1,&q,NULL)==SQLITE_OK){
  rc=sqlite3_bind_text(q,1,reference,-1,SQLITE_TRANSIENT);
  if(rc==SQLITE_OK)rc=sqlite3_step(q);
 }
 sqlite3_finalize(q);
 struct json_object *reply=json_object_new_object();if(!reply)return NULL;
 json_object_object_add(reply,"ok",json_object_new_boolean(rc==SQLITE_ROW));
 /* 绑定或查询中断时继续拒绝读取，但不能把存储故障报成身份不匹配。 */
 if(rc!=SQLITE_ROW)json_object_object_add(reply,"error",json_object_new_string(
  valid&&rc!=SQLITE_DONE?"identity_storage_error":"identity_credential_denied"));
 return reply;
}
