/* 仅输出本轮序号与固定状态，避免将子任务正文写入终端日志。 */
static void cli_child_event(void *ctx,const char *name,const char *data){
    (void)ctx;
    if(!name||strcmp(name,"agent.children.states")||!data||strlen(data)>512)return;
    struct json_object *rows=dunlin_json_parse(data,strlen(data));
    size_t n=json_object_is_type(rows,json_type_array)?json_object_array_length(rows):0;
    const char *keys[]={"running","queued","waiting","succeeded","failed","cancelled","interrupted","unknown","cancel_requested"};
    char line[1024];
    int used=snprintf(line,sizeof line,CLI_UI(label_subagents_e878f446),n);
    if(n&&n<=8){
        for(size_t i=0;i<n;i++){
            struct json_object *v=json_object_array_get_idx(rows,i);
            const char *s=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
            size_t k=0;
            while(s&&k<sizeof keys/sizeof *keys&&strcmp(s,keys[k]))k++;
            if(!s||k==sizeof keys/sizeof *keys){json_object_put(rows);return;}
            if(used<0||(size_t)used>=sizeof line){json_object_put(rows);return;}
            int written=snprintf(line+used,sizeof line-(size_t)used," #%zu=%s",i+1,CLI_DIAGNOSTIC(keys[k]));
            if(written<0||(size_t)written>=sizeof line-(size_t)used){json_object_put(rows);return;}
            used+=written;
        }
        fprintf(stderr,"%s\n",line);
    }
    json_object_put(rows);
}
