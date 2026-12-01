enum { INSTALLED_CLOSURE_LIMIT=500 };
typedef struct {
 dc_store *store;
 const char *source;
 J *root;
 J *manifests[INSTALLED_CLOSURE_LIMIT];
 size_t count;
} installed_closure;

static dunlin_catalog_plan_status installed_dependency(void *raw,dunlin_catalog_key key,dunlin_catalog_candidate *out){
 installed_closure *input=raw;
 J *manifest=eq(str(input->root,"packageId"),key.package)&&eq(str(input->root,"version"),key.version)?
   json_object_get(input->root):installed_manifest(input->store,input->source,key.package,key.version,NULL);
 if(!manifest)return DUNLIN_CATALOG_PLAN_UNAVAILABLE;
 J *pins=manifest_dependency_pins(manifest);
 if(!pins){json_object_put(manifest);return DUNLIN_CATALOG_PLAN_INVALID;}
 if(input->count==INSTALLED_CLOSURE_LIMIT){json_object_put(manifest);return DUNLIN_CATALOG_PLAN_LIMIT;}
 input->manifests[input->count++]=manifest;
 *out=(dunlin_catalog_candidate){manifest,json_object_array_length(pins)};
 return DUNLIN_CATALOG_PLAN_OK;
}

const char *dc_catalog_dependencies_error(dc_store *s,const char *source,J *manifest){
 J *deps=get(manifest,"dependencies");
 if(!deps||(json_object_is_type(deps,json_type_array)&&!json_object_array_length(deps)))return NULL;
 if(!source||strncmp(source,"catalog:",8)||!ident(source+8)||!manifest_dependency_pins(manifest))
  return "invalid_catalog_dependency";
 installed_closure input={.store=s,.source=source,.root=manifest};
 dunlin_catalog_key key={str(manifest,"packageId"),str(manifest,"version")};
 dunlin_catalog_plan_item items[INSTALLED_CLOSURE_LIMIT];
 size_t used=0;
 dunlin_catalog_plan_status status=dunlin_catalog_plan_build(key,installed_dependency,review_dependency,&input,
     items,INSTALLED_CLOSURE_LIMIT,&used,NULL);
 for(size_t i=0;i<input.count;i++)json_object_put(input.manifests[i]);
 return status==DUNLIN_CATALOG_PLAN_OK?NULL:"catalog_dependency_unavailable";
}
