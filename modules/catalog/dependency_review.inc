/* The signed Desktop snapshot provides candidates to the independent C resolver. */
typedef struct {
 dc_store *store;
 J *snapshot;
 const char *error;
} catalog_review_input;

static dunlin_catalog_plan_status review_lookup(void *raw,dunlin_catalog_key key,dunlin_catalog_candidate *result){
 catalog_review_input *input=raw;
 J *entry=NULL,*candidate=catalog_find_version(input->snapshot,key.package,key.version,&entry);
 if(!candidate)input->error="version_missing";
 else if(catalog_withdrawn(input->snapshot,key.package,key.version))input->error="version_withdrawn";
 else input->error=version_gate(input->store,candidate,str(entry,"kind"),0);
 if(input->error)return DUNLIN_CATALOG_PLAN_UNAVAILABLE;
 *result=(dunlin_catalog_candidate){candidate,json_object_array_length(get(candidate,"dependencies"))};
 return DUNLIN_CATALOG_PLAN_OK;
}

static int review_dependency(void *raw,const void *candidate,size_t index,dunlin_catalog_key *result){
 (void)raw;
 J *dependency=json_object_array_get_idx(get((J*)candidate,"dependencies"),index);
 if(!json_object_is_type(dependency,json_type_object)||json_object_object_length(dependency)!=2)return 0;
 const char *package=str(dependency,"packageId"),*version=str(dependency,"version");
 if(!ident(package)||!text(version,128))return 0;
 *result=(dunlin_catalog_key){package,version};
 return 1;
}

static void review_text(J *object,const char *key,const char *value){
 json_object_object_add(object,key,json_object_new_string(value));
}

static J *review_failure(dunlin_catalog_plan_status status,const char *detail,dunlin_catalog_key problem){
 const char *error="invalid_catalog_dependency";
 switch(status){
 case DUNLIN_CATALOG_PLAN_UNAVAILABLE: if(detail)error=detail;break;
 case DUNLIN_CATALOG_PLAN_CYCLE: error="catalog_dependency_cycle";break;
 case DUNLIN_CATALOG_PLAN_CONFLICT: error="catalog_dependency_version_conflict";break;
 case DUNLIN_CATALOG_PLAN_LIMIT: error="catalog_dependency_limit";break;
 case DUNLIN_CATALOG_PLAN_NO_MEMORY: error="storage_error";break;
 default: break;
 }
 J *data=json_object_new_object();
 if(data){
  if(problem.package)review_text(data,"package",problem.package);
  if(problem.version)review_text(data,"version",problem.version);
 }
 return reply(0,error,data);
}

static int review_installed(dc_store *s,const char *id,dunlin_catalog_key key,const char *digest){
 sqlite3_stmt *q=prep(s,"SELECT 1 FROM catalog_packages p WHERE p.source=? AND p.package=? AND p.version=? AND p.digest=?"
    " AND ((p.kind='skill' AND EXISTS(SELECT 1 FROM skill_versions v WHERE v.source='catalog:'||p.source"
    " AND v.package=p.package AND v.version=p.version AND v.quarantined=0))"
    " OR (p.kind IN('plugin','theme') AND EXISTS(SELECT 1 FROM extension_versions v WHERE v.source='catalog:'||p.source"
    " AND v.package=p.package AND v.version=p.version AND v.quarantined=0)))");
 if(!q)return -1;
 db_bind(q,1,id);db_bind(q,2,key.package);db_bind(q,3,key.version);db_bind(q,4,digest);
 int status=sqlite3_step(q);
 sqlite3_finalize(q);
 return status==SQLITE_ROW?1:status==SQLITE_DONE?0:-1;
}

static J *review_rows(dc_store *s,const char *id,J *snapshot,J *review,
                      const dunlin_catalog_plan_item *items,size_t count){
 J *rows=json_object_new_array(),*installed=json_object_new_array();
 if(!rows||!installed)goto fail;
 for(size_t i=0;i<count;i++){
  dunlin_catalog_key key=items[i].key;
  J *version=(J*)items[i].candidate,*entry=NULL;
  if(!catalog_find_version(snapshot,key.package,key.version,&entry))goto fail;
  J *row=json_object_new_object();
  if(!row)goto fail;
  if(json_object_array_add(rows,row)){json_object_put(row);goto fail;}
  review_text(row,"package",key.package);
  review_text(row,"version",key.version);
  review_text(row,"displayName",str(entry,"displayName"));
  review_text(row,"kind",str(entry,"kind"));
  review_text(row,"digest",str(version,"digest"));
  review_text(row,"manifestDigest",str(version,"manifestDigest"));
  int local=review_installed(s,id,key,str(version,"digest"));
  if(local<0)goto fail;
  if(local){
   J *name=json_object_new_string(key.package);
   if(!name||json_object_array_add(installed,name)){json_object_put(name);goto fail;}
  }
 }
 json_object_object_add(review,"items",rows);
 return installed;
fail:
 json_object_put(rows);json_object_put(installed);return NULL;
}

static J *dependency_review_locked(dc_store *s,J *request,J **admitted_snapshot){
 const char *id=str(request,"source");
 dunlin_catalog_key root={str(request,"package"),str(request,"version")};
 if(!ident(id)||!ident(root.package)||!text(root.version,128))return fail("invalid_package_reference");
 J *snapshot=NULL,*review=NULL,*result=NULL;
 sqlite3_stmt *q=prep(s,"SELECT s.url,s.public_key,s.payload,p.digest FROM catalog_sources s"
                        " LEFT JOIN catalog_page_snapshots p ON p.source=s.id WHERE s.id=? AND s.enabled=1");
 if(q)db_bind(q,1,id);
 int state=q?sqlite3_step(q):SQLITE_ERROR;
 if(state==SQLITE_ROW){
  const char *payload=(const char*)sqlite3_column_text(q,2);
  snapshot=payload?dunlin_json_parse(payload,strlen(payload)):NULL;
  const char *page_digest=(const char*)sqlite3_column_text(q,3);
  if(valid_payload(snapshot)&&(!page_digest||hex(page_digest,64)))review=json_object_new_object();
  if(review){
   /* The source identity includes the configured URL and pinned Ed25519 key. */
   review_text(review,"source",id);
   review_text(review,"url",(const char*)sqlite3_column_text(q,0));
   review_text(review,"publicKey",(const char*)sqlite3_column_text(q,1));
   review_text(review,"catalogID",str(snapshot,"catalogId"));
   review_text(review,"keyID",str(snapshot,"keyId"));
   char digest[65];
   if(page_digest)snprintf(digest,sizeof digest,"%s",page_digest);
   else dc_sha256(payload,strlen(payload),digest);
   review_text(review,"sourceDigest",digest);
   json_object_object_add(review,"revision",json_object_get(get(snapshot,"revision")));
   review_text(review,"package",root.package);
   review_text(review,"version",root.version);
  }
 }
 sqlite3_finalize(q);
 if(!review){
  result=fail(state==SQLITE_ROW||state==SQLITE_DONE?"catalog_missing_or_expired":"storage_error");
  goto done;
 }

 size_t capacity=json_object_array_length(get(snapshot,"entries")),count=0;
 if(!capacity){result=review_failure(DUNLIN_CATALOG_PLAN_UNAVAILABLE,"version_missing",root);goto done;}
 dunlin_catalog_plan_item *items=calloc(capacity,sizeof *items);
 if(!items){result=fail("storage_error");goto done;}
 catalog_review_input input={.store=s,.snapshot=snapshot};
 dunlin_catalog_key problem={0};
 dunlin_catalog_plan_status status=dunlin_catalog_plan_build(root,review_lookup,review_dependency,&input,
                                                            items,capacity,&count,&problem);
 J *installed=status==DUNLIN_CATALOG_PLAN_OK?review_rows(s,id,snapshot,review,items,count):NULL;
 free(items);
 if(status!=DUNLIN_CATALOG_PLAN_OK){result=review_failure(status,input.error,problem);goto done;}
 if(!installed){result=fail("storage_error");goto done;}
 /* Installed state is informative and may change independently of the signed review. */
 const char *wire=json_object_to_json_string_ext(review,JSON_C_TO_STRING_PLAIN);
 char plan_digest[65];
 dc_sha256(wire,strlen(wire),plan_digest);
 review_text(review,"planDigest",plan_digest);
 json_object_object_add(review,"installed",installed);
 result=reply(1,NULL,json_object_get(review));
 if(result&&admitted_snapshot)*admitted_snapshot=json_object_get(snapshot);
done:
 json_object_put(review);json_object_put(snapshot);
 return result;
}

static J *dependency_review(dc_store *s,J *request,J **snapshot){
 if(!sql(s,"BEGIN"))return fail("storage_error");
 J *result=dependency_review_locked(s,request,snapshot);
 if(sql(s,"COMMIT"))return result;
 sql(s,"ROLLBACK");
 if(snapshot){json_object_put(*snapshot);*snapshot=NULL;}
 json_object_put(result);
 return fail("storage_error");
}
