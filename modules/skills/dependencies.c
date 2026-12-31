#include "dunlin/skill_dependencies.h"
#include "dunlin/catalog_plan.h"
#include "../json_fields.h"
#include <stdlib.h>

typedef struct json_object J;

typedef struct {
 J *row,*pins,*issue;
 int loaded;
} skill_dependency_member;

typedef struct {
 dl_skill_pins load;
 void *user;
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
  if(!source||!package||!version||strcmp(scope->source,source)||
     strcmp(key.package,package)||strcmp(key.version,version))continue;
  if(!member->loaded){
   member->pins=scope->load(scope->user,source,package,version);
   member->loaded=1;
  }
  if(!json_object_is_type(member->pins,json_type_array))return DUNLIN_CATALOG_PLAN_UNAVAILABLE;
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
int dl_skill_dependencies(J *rows,int frozen,dl_skill_pins load,void *user){
 if(!json_object_is_type(rows,json_type_array)||!load)return 0;
 size_t total=json_object_array_length(rows),count=0;
 for(size_t i=0;i<total;i++){
  J *row=json_object_array_get_idx(rows,i);
  if(skill_enabled(row)&&catalog_skill_source(row))count++;
 }
 if(!count)return 1;
 skill_dependency_member *members=calloc(count,sizeof *members);
 dunlin_catalog_plan_item *items=calloc(count,sizeof *items);
 if(!members||!items){free(members);free(items);return 0;}
 for(size_t i=0,j=0;i<total;i++){
  J *row=json_object_array_get_idx(rows,i);
  if(skill_enabled(row)&&catalog_skill_source(row))members[j++].row=row;
 }
 skill_dependency_scope scope={.load=load,.user=user,.members=members,.count=count};
 int ok=1;
 for(size_t i=0;ok&&i<count;i++){
  J *row=members[i].row;
  scope.source=catalog_skill_source(row);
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

const char *dl_skill_resource_digest(J *rows, J *arguments)
{
    const char *source = str(arguments, "source"), *package = str(arguments, "package");
    const char *path = str(arguments, "path"), *digest = NULL;
    if (!source || !*source || !package || !*package || !path || !*path ||
        !json_object_is_type(rows, json_type_array)) return NULL;
    int matched = 0;
    for (size_t i = 0; i < json_object_array_length(rows); ++i) {
        J *row = json_object_array_get_idx(rows, i);
        if (!eq(source, str(row, "source")) || !eq(package, str(row, "package"))) continue;
        J *selected = get(row, "selected"), *files = get(selected, "resources");
        if (matched || !json_object_is_type(get(row, "enabled"), json_type_boolean) ||
            !skill_enabled(row) || json_object_get_boolean(get(row, "blocked")) ||
            json_object_get_boolean(get(selected, "quarantined")) ||
            !json_object_is_type(files, json_type_array)) return NULL;
        matched = 1;
        for (size_t j = 0; j < json_object_array_length(files); ++j) {
            J *file = json_object_array_get_idx(files, j);
            if (!eq(path, str(file, "path"))) continue;
            if (digest) return NULL;
            digest = str(file, "digest");
            if (!digest || strlen(digest) != 64 || strspn(digest, "0123456789abcdef") != 64)
                return NULL;
        }
    }
    return digest;
}
