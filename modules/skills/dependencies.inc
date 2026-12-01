typedef struct {
 J *row,*pins,*issue;
 int loaded;
} skill_dependency_member;

typedef struct {
 dc_store *store;
 skill_dependency_member *members;
 size_t count;
 const char *source;
} skill_dependency_scope;

static int skill_enabled(J *row){
 return json_object_get_boolean(get(row,"enabled"));
}

static const char *catalog_skill_source(J *row){
 const char *source=str(row,"source");
 return source&&!strncmp(source,"catalog:",8)?source:NULL;
}

static dunlin_catalog_plan_status scoped_dependency(void *raw,dunlin_catalog_key key,dunlin_catalog_candidate *out){
 skill_dependency_scope *scope=raw;
 for(size_t i=0;i<scope->count;i++){
  skill_dependency_member *member=&scope->members[i];
  J *row=member->row;
  const char *source=catalog_skill_source(row),*package=str(row,"package"),*version=str(get(row,"selected"),"version");
  if(!source||!package||!version||!skill_enabled(row)||strcmp(scope->source,source)||
     strcmp(key.package,package)||strcmp(key.version,version))continue;
  if(!member->loaded){
   member->pins=dc_catalog_skill_dependencies(scope->store,source,package,version);
   member->loaded=1;
  }
  if(!member->pins)return DUNLIN_CATALOG_PLAN_UNAVAILABLE;
  *out=(dunlin_catalog_candidate){member,json_object_array_length(member->pins)};
  return DUNLIN_CATALOG_PLAN_OK;
 }
 return DUNLIN_CATALOG_PLAN_UNAVAILABLE;
}

static int scoped_dependency_key(void *raw,const void *candidate,size_t index,dunlin_catalog_key *out){
 (void)raw;
 const skill_dependency_member *member=candidate;
 J *pin=json_object_array_get_idx(member->pins,index);
 *out=(dunlin_catalog_key){str(pin,"packageId"),str(pin,"version")};
 return out->package&&out->version;
}

static J *skill_dependency_issue(dunlin_catalog_key key){
 J *issue=json_object_new_object();
 if(issue){
  json_object_object_add(issue,"package",json_object_new_string(key.package?key.package:""));
  json_object_object_add(issue,"version",json_object_new_string(key.version?key.version:""));
 }
 return issue;
}

/* Evaluate each closure against the same effective scope before marking any
 * root blocked. Independent Skills and stored binding intents are untouched. */
static int skill_dependencies(dc_store *s,J *rows,int frozen){
 size_t count=json_object_array_length(rows);
 int has_catalog=0;
 for(size_t i=0;i<count&&!has_catalog;i++){
  J *row=json_object_array_get_idx(rows,i);
  has_catalog=skill_enabled(row)&&catalog_skill_source(row)!=NULL;
 }
 if(!has_catalog)return 1;
 skill_dependency_member *members=calloc(count,sizeof *members);
 dunlin_catalog_plan_item *items=calloc(count,sizeof *items);
 if(!members||!items){free(members);free(items);return 0;}
 for(size_t i=0;i<count;i++)members[i].row=json_object_array_get_idx(rows,i);
 skill_dependency_scope scope={.store=s,.members=members,.count=count};
 int ok=1;
 for(size_t i=0;ok&&i<count;i++){
  J *row=members[i].row;
  scope.source=catalog_skill_source(row);
  if(!scope.source||!skill_enabled(row))continue;
  dunlin_catalog_key root={str(row,"package"),str(get(row,"selected"),"version")},problem={0};
  size_t used=0;
  dunlin_catalog_plan_status status=dunlin_catalog_plan_build(root,scoped_dependency,scoped_dependency_key,
                                                              &scope,items,count,&used,&problem);
  if(status==DUNLIN_CATALOG_PLAN_OK)continue;
  if(frozen||status==DUNLIN_CATALOG_PLAN_NO_MEMORY)ok=0;
  else{
   members[i].issue=skill_dependency_issue(problem);
   if(!members[i].issue)ok=0;
  }
 }
 for(size_t i=0;i<count;i++){
  if(ok&&members[i].issue){
   json_object_object_add(members[i].row,"enabled",json_object_new_boolean(0));
   json_object_object_add(members[i].row,"dependencyIssue",json_object_get(members[i].issue));
  }
  json_object_put(members[i].issue);
  json_object_put(members[i].pins);
 }
 free(items);
 free(members);
 return ok;
}
