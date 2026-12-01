/* Portable content is authored separately. Only these four reviewed fields cross
 * identities. The sender's approval digest and local provenance stay local. */
static const char shared_format[]="dunlin.reviewed-skill.v1";

static J *shared_package(J *fields,char digest[65]){
 if(!json_object_is_type(fields,json_type_object)||json_object_object_length(fields)!=4)return NULL;
 J *content=draft_fields(fields,0);
 if(!content)return NULL;
 char *body=approved_body(content);
 if(!body){json_object_put(content);return NULL;}
 free(body);
 J *package=json_object_new_object();
 if(!package){json_object_put(content);return NULL;}
 json_object_object_add(package,"format",json_object_new_string(shared_format));
 json_object_object_add(package,"content",content);
 const char *canonical=json_object_to_json_string_ext(package,JSON_C_TO_STRING_PLAIN);
 dc_sha256(canonical,strlen(canonical),digest);
 json_object_object_add(package,"digest",json_object_new_string(digest));
 return package;
}

static J *draft_share(dc_store *s,J *request,const char *id,int64_t revision,int exporting){
 char digest[65],eligibility[65];
 J *package=shared_package(get(request,"content"),digest);
 if(!package)return reply(0,"invalid_shared_skill",NULL);
 if(!sql(s,"BEGIN")){json_object_put(package);return reply(0,"storage_error",NULL);}
 J *draft=draft_row(s,id);
 const char *error=NULL;
 if(!draft||json_object_get_int64(get(draft,"revision"))!=revision||
    !json_object_get_boolean(get(draft,"approved")))error="skill_draft_changed";
 else if(!draft_source_current(s,draft))error="skill_draft_source_unavailable";
 else{
  char review[224];
  int len=snprintf(review,sizeof review,"%s:%lld:%s:%s",id,(long long)revision,str(draft,"digest"),digest);
  if(len<0||(size_t)len>=sizeof review)error="storage_error";
  else{
   dc_sha256(review,(size_t)len,eligibility);
   if(exporting&&!equal(eligibility,str(request,"reviewDigest")))error="skill_share_review_changed";
  }
 }
 json_object_put(draft);
 if(error||!sql(s,"COMMIT")){
  sql(s,"ROLLBACK");
  json_object_put(package);
  return reply(0,error?error:"storage_error",NULL);
 }
 if(exporting)return reply(1,NULL,package);
 J *data=json_object_new_object();
 if(!data){json_object_put(package);return reply(0,"out_of_memory",NULL);}
 json_object_object_add(data,"package",package);
 json_object_object_add(data,"reviewDigest",json_object_new_string(eligibility));
 return reply(1,NULL,data);
}

static J *shared_install(dc_store *s,J *package,const char *digest){
 J *content=get(package,"content");
 const char *title=str(content,"title");
 char source[80],version[64];
 snprintf(source,sizeof source,"shared:%s",digest);
 snprintf(version,sizeof version,"1.0.0+%.24s",digest);
 char *body=approved_body(content);
 if(!body)return reply(0,"out_of_memory",NULL);
 sqlite3_stmt *q=prep(s,"INSERT INTO skill_versions(source,package,version,digest,name,description,body,resources)"
     " VALUES(?,?,?,?,?,?,?,'[]') ON CONFLICT(source,package,version) DO UPDATE SET digest=excluded.digest"
     " WHERE skill_versions.digest=excluded.digest AND skill_versions.quarantined=0");
 if(q){
  const char *values[]={source,title,version,digest,title,str(content,"applicability"),body};
  for(int i=0;i<7;i++)bind(q,i+1,values[i]);
 }
 int ok=step(q);
 free(body);
 if(!ok)return reply(0,"storage_error",NULL);
 if(sqlite3_changes(s->db)!=1)return reply(0,"immutable_version_conflict",NULL);
 return reply(1,NULL,draft_installation(source,title,version,digest));
}

static J *shared_request(dc_store *s,J *request,int importing){
 J *input=get(request,"package");
 if(!json_object_is_type(input,json_type_object)||json_object_object_length(input)!=3||
    !equal(str(input,"format"),shared_format))return reply(0,"invalid_shared_skill",NULL);
 char digest[65];
 J *package=shared_package(get(input,"content"),digest);
 if(!package)return reply(0,"invalid_shared_skill",NULL);
 if(!equal(str(input,"digest"),digest)){
  json_object_put(package);
  return reply(0,"shared_skill_digest_mismatch",NULL);
 }
 if(!importing)return reply(1,NULL,package);
 J *result=equal(str(request,"reviewDigest"),digest)?shared_install(s,package,digest):
     reply(0,"skill_share_review_changed",NULL);
 json_object_put(package);
 return result;
}
