/* 只在桌面宿主编译。命令收窄为固定操作，模型工具不能传入底层请求、
 * 身份、向量、作业票据或凭据。全局和项目就是 GUI 的资料集合。 */
#include "dunlin/knowledge.h"
#include "../../desktop/internal.h"
#include "../../modules/knowledge/vector_store.h"
#include "dunlin/local_index_host.h"
#if defined(__APPLE__)
int cli_desktop_owner_macos_embedding_load(void *,const char *,char **);
#endif

static const char *cli_knowledge_help(void){
    return
    CLI_ORIGINAL_help_knowledge_requires_identity_globa_9fe00e03
    CLI_ORIGINAL_help_knowledge_collections_knowledge_l_19897d10
    CLI_ORIGINAL_help_knowledge_graph_get_knowledge_a19434fc
#ifdef __APPLE__
    CLI_ORIGINAL_help_knowledge_graph_incoming_incoming_a53481ba
    CLI_ORIGINAL_help_each_direction_scans_the_87092d32
#endif
    CLI_ORIGINAL_help_local_metadata_only_outgoing_4745b57b
    CLI_ORIGINAL_help_pass_next_the_host_f762dfb9
    CLI_ORIGINAL_help_stdin_knowledge_import_local_0ccf2607
    CLI_ORIGINAL_help_knowledge_search_local_keywords_e6442be4
    CLI_ORIGINAL_help_revision_knowledge_source_text_91d16b9d
    CLI_ORIGINAL_help_revision_knowledge_read_knowledge_5e491e9f
    CLI_ORIGINAL_help_knowledge_memory_list_get_ec14464a
    CLI_ORIGINAL_help_knowledge_memory_subjects_knowled_f6868023
    CLI_ORIGINAL_help_stdin_knowledge_memory_add_cd1629f3
    CLI_ORIGINAL_help_stdin_knowledge_memory_from_ec44afc5
    CLI_ORIGINAL_help_linked_default_follows_chat_deb2cf71
    CLI_ORIGINAL_help_for_independent_retention_use_c1cde57d
    CLI_ORIGINAL_help_revision_knowledge_memory_evidenc_ad76b447
#ifdef __APPLE__
    CLI_ORIGINAL_help_revision_stdin_knowledge_memory_a475ff23
#endif
    CLI_ORIGINAL_help_revision_knowledge_memory_edit_af3363d5
    CLI_ORIGINAL_help_knowledge_memory_source_pause_7419d066
    CLI_ORIGINAL_help_knowledge_index_status_queue_8f2ef8c6
    CLI_ORIGINAL_help_knowledge_index_enable_ipv_8d32fa66
    CLI_ORIGINAL_help_knowledge_index_disable_knowledge_6fd6e743
    CLI_ORIGINAL_help_knowledge_index_quota_knowledge_a6ab464f
    CLI_ORIGINAL_help_knowledge_search_local_knowledge_5a53b738
    CLI_ORIGINAL_help_the_above_tick_and_7833cefc
    CLI_ORIGINAL_help_knowledge_index_tick_bearer_54d1512c
    CLI_ORIGINAL_help_knowledge_memory_search_local_da976883
    CLI_ORIGINAL_help_enabled_hosts_may_index_3c7e330a
    CLI_ORIGINAL_help_confirm_private_reads_and_c178b7cb;
}

typedef enum {
    CLI_KB_COLLECTIONS, CLI_KB_LIST, CLI_KB_GET, CLI_KB_READ, CLI_KB_IMPORT, CLI_KB_SEARCH,
    CLI_KB_SOURCE, CLI_KB_MOVE, CLI_KB_REINDEX, CLI_KB_REMOVE, CLI_KB_SUBJECTS, CLI_KB_SUBJECT_ADD,
    CLI_KB_ADD, CLI_KB_FROM, CLI_KB_EVIDENCE, CLI_KB_EDIT, CLI_KB_SET, CLI_KB_POLICY, CLI_KB_QUEUE, CLI_KB_SETTINGS,
    CLI_KB_PAUSE, CLI_KB_RESUME, CLI_KB_REBUILD, CLI_KB_ENABLE, CLI_KB_DISABLE, CLI_KB_QUOTA,
    CLI_KB_SWEEP, CLI_KB_TICK, CLI_KB_GRAPH, CLI_KB_NEIGHBORS
} cli_kb_action;

enum {
    CLI_KB_VIEW=1, CLI_KB_REV=2, CLI_KB_TERMINAL=4, CLI_KB_MEMORY=8,
    CLI_KB_VECTOR=16, CLI_KB_LOOPBACK=32, CLI_KB_STDIN=64, CLI_KB_BEARER=128
};
typedef struct {
    const char *name,*op;
    cli_kb_action action;
    unsigned flags;
} cli_kb_command;

static const cli_kb_command cli_kb_commands[]={
    {"collections","projects.list",CLI_KB_COLLECTIONS,CLI_KB_VIEW},
    {"list","knowledge.list",CLI_KB_LIST,CLI_KB_VIEW},
    {"graph-get","graph.get",CLI_KB_GRAPH,CLI_KB_VIEW},
    {"graph-neighbors","graph.neighbors",CLI_KB_NEIGHBORS,CLI_KB_VIEW},
#ifdef __APPLE__
    {"graph-incoming","graph.incoming",CLI_KB_NEIGHBORS,CLI_KB_VIEW},
#endif
    {"get","graph.get",CLI_KB_GET,CLI_KB_VIEW},
    {"read","graph.get",CLI_KB_READ,CLI_KB_VIEW|CLI_KB_REV|CLI_KB_TERMINAL},
    {"import","knowledge.add",CLI_KB_IMPORT,CLI_KB_STDIN},
    {"search","knowledge.search.page",CLI_KB_SEARCH,CLI_KB_VIEW},
    {"search-local","knowledge.search.page",CLI_KB_SEARCH,CLI_KB_TERMINAL|CLI_KB_LOOPBACK},
    {"search-local-bearer","knowledge.search.page",CLI_KB_SEARCH,CLI_KB_TERMINAL|CLI_KB_LOOPBACK|CLI_KB_BEARER},
    {"source","knowledge.source",CLI_KB_SOURCE,CLI_KB_VIEW|CLI_KB_REV},
    {"move","knowledge.move",CLI_KB_MOVE,CLI_KB_REV|CLI_KB_TERMINAL},
    {"reindex","knowledge.reindex",CLI_KB_REINDEX,CLI_KB_REV},
    {"remove","knowledge.remove",CLI_KB_REMOVE,CLI_KB_REV|CLI_KB_TERMINAL},
    {"memory-list","memory.list",CLI_KB_LIST,CLI_KB_MEMORY|CLI_KB_VIEW},
    {"memory-get","graph.get",CLI_KB_GET,CLI_KB_MEMORY|CLI_KB_VIEW},
    {"memory-read","graph.get",CLI_KB_READ,CLI_KB_MEMORY|CLI_KB_VIEW|CLI_KB_REV|CLI_KB_TERMINAL},
    {"memory-search","knowledge.search.page",CLI_KB_SEARCH,CLI_KB_MEMORY|CLI_KB_VIEW},
    {"memory-search-local","knowledge.search.page",CLI_KB_SEARCH,CLI_KB_MEMORY|CLI_KB_TERMINAL|CLI_KB_LOOPBACK},
    {"memory-search-local-bearer","knowledge.search.page",CLI_KB_SEARCH,CLI_KB_MEMORY|CLI_KB_TERMINAL|CLI_KB_LOOPBACK|CLI_KB_BEARER},
    {"memory-subjects","memory.subjects",CLI_KB_SUBJECTS,CLI_KB_MEMORY|CLI_KB_VIEW},
    {"memory-subject-add","memory.subject.add",CLI_KB_SUBJECT_ADD,CLI_KB_MEMORY|CLI_KB_TERMINAL},
    {"memory-add","memory.create",CLI_KB_ADD,CLI_KB_MEMORY|CLI_KB_STDIN},
    {"memory-from","memory.create",CLI_KB_FROM,CLI_KB_MEMORY|CLI_KB_STDIN},
    {"memory-evidence","graph.neighbors",CLI_KB_EVIDENCE,CLI_KB_MEMORY|CLI_KB_VIEW|CLI_KB_REV},
    {"memory-edit","memory.update",CLI_KB_EDIT,CLI_KB_MEMORY|CLI_KB_REV|CLI_KB_TERMINAL},
    {"memory-set","memory.update",CLI_KB_SET,CLI_KB_MEMORY|CLI_KB_REV|CLI_KB_TERMINAL},
    {"memory-remove","memory.remove",CLI_KB_REMOVE,CLI_KB_MEMORY|CLI_KB_REV|CLI_KB_TERMINAL},
    {"memory-source","memory.source.policy",CLI_KB_POLICY,CLI_KB_MEMORY},
    {"index-status","knowledge.index.status",CLI_KB_QUEUE,CLI_KB_VIEW},
    {"index-settings","local.settings",CLI_KB_SETTINGS,CLI_KB_VIEW},
    {"index-pause","knowledge.index.pause",CLI_KB_PAUSE,CLI_KB_TERMINAL},
    {"index-resume","knowledge.index.pause",CLI_KB_RESUME,CLI_KB_TERMINAL},
    {"index-rebuild","knowledge.index.rebuild",CLI_KB_REBUILD,CLI_KB_TERMINAL},
    {"index-enable","local.configure",CLI_KB_ENABLE,CLI_KB_TERMINAL|CLI_KB_VECTOR},
    {"index-disable","local.configure",CLI_KB_DISABLE,CLI_KB_TERMINAL|CLI_KB_VECTOR},
    {"index-quota","quota",CLI_KB_QUOTA,CLI_KB_TERMINAL|CLI_KB_VECTOR},
    {"index-sweep","sweep",CLI_KB_SWEEP,CLI_KB_TERMINAL|CLI_KB_VECTOR},
    {"index-tick","local.settings",CLI_KB_TICK,CLI_KB_TERMINAL|CLI_KB_LOOPBACK},
    {"index-tick-bearer","local.settings",CLI_KB_TICK,CLI_KB_TERMINAL|CLI_KB_LOOPBACK|CLI_KB_BEARER},
    {NULL,NULL,0,0}
};

static int cli_kb_id(const char *id){
    return id&&*id&&strlen(id)<=128&&!id[strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:@+-")];
}
/* 图谱标识可含斜线，只传给知识接口，不解析为路径。 */
static int cli_kb_graph_id(const char *id){
    return id&&*id&&strlen(id)<=128&&!id[strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:@+-/")];
}
static int cli_kb_model(const char *name){
    return name&&*name&&name[0]!='/'&&strlen(name)<=128&&!strstr(name,"//")&&!strstr(name,"../")&&
        !name[strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._:@+-/")];
}
static int cli_kb_hash(const char *s){
    return s&&strlen(s)==64&&strspn(s,"0123456789abcdef")==64;
}
static int cli_kb_cursor(const char *s){
    const char *hex="0123456789abcdef";
    return s&&strlen(s)==98&&strspn(s,hex)==64&&s[64]==':'&&strspn(s+65,hex)==16&&
        s[81]==':'&&strspn(s+82,hex)==16;
}
static const char *cli_kb_string(Json *v){
    const char *s=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
    return s&&text_is(v,s)?s:NULL;
}
static int cli_kb_number(Json *q,const char *name,int64_t n){
    return n>=0&&add_value(q,name,json_object_new_int64(n));
}
static int cli_kb_bool(Json *q,const char *name,int value){
    return add_value(q,name,json_object_new_boolean(value));
}
static int cli_kb_scope(Json *q,const char *arg,int memory,int all){
    const char *scope=NULL,*id="";
    if(!strcmp(arg,"global"))scope="global";
    else if(all&&!strcmp(arg,"all"))scope="all";
    else if(!strncmp(arg,"project:",8)&&cli_desktop_id(arg+8)){scope="project";id=arg+8;}
    else if(memory&&!strncmp(arg,"chat:",5)&&cli_desktop_id(arg+5)){scope="chat";id=arg+5;}
    return scope&&add_text(q,"scope",scope)&&add_text(q,"scopeID",id);
}
static int cli_kb_label(const char *s,size_t maximum){
    return s&&setting_label(s,maximum)&&!strpbrk(s,"/\\");
}
static int cli_kb_query_text(const char *s){
    return *s&&strlen(s)<=4096&&s[strspn(s," \t\r\n")]&&ah_utf8_text(s,strlen(s));
}

static int cli_kb_arguments(const cli_kb_command *cmd,Json *q,int n,char **a,int64_t revision,int input){
    int memory=!!(cmd->flags&CLI_KB_MEMORY);
    int lexical=cmd->action==CLI_KB_SEARCH&&(cmd->flags&CLI_KB_VIEW);
    if((cmd->flags&CLI_KB_REV)?revision<1:revision!=-1)return 0;
    if(!lexical&&input!=!!(cmd->flags&CLI_KB_STDIN))return 0;
    if(!add_text(q,"op",cmd->op)||(revision>0&&!cli_kb_number(q,"revision",revision)))return 0;
    switch(cmd->action){
        case CLI_KB_GRAPH:
            return n==1&&cli_kb_graph_id(a[0])&&add_text(q,"id",a[0]);
        case CLI_KB_NEIGHBORS:{
            int64_t limit=n>=3?cli_desktop_number(a[2],100):25;
            return n>=2&&n<=4&&limit>0&&cli_kb_graph_id(a[0])&&cli_kb_graph_id(a[1])&&
                add_text(q,"id",a[0])&&add_text(q,"type",a[1])&&cli_kb_number(q,"limit",limit)&&
                (n<4||(cli_kb_hash(a[3])&&add_text(q,"cursor",a[3])));
        }
        case CLI_KB_LIST:{
            int64_t after=n>=2?cli_desktop_number(a[1],INT64_MAX):0;
            int64_t limit=n>=3?cli_desktop_number(a[2],100):25;
            return n<=3&&limit>0&&cli_kb_scope(q,n?a[0]:"all",memory,1)&&
                cli_kb_number(q,"after",after)&&cli_kb_number(q,"limit",limit);
        }
        case CLI_KB_IMPORT:
            return n==3&&cli_kb_id(a[0])&&strlen(a[0])<=96&&cli_kb_label(a[1],256)&&
                add_text(q,"id",a[0])&&add_text(q,"name",a[1])&&cli_kb_scope(q,a[2],0,0);
        case CLI_KB_SEARCH:{
            int fields=input?1:2;
            return (n==fields||(lexical&&n==fields+1))&&cli_kb_scope(q,a[0],memory,0)&&
                add_text(q,"kind",memory?"memory":"chunk")&&cli_kb_bool(q,"related",!memory)&&
                (input||(cli_kb_query_text(a[1])&&add_text(q,"query",a[1])))&&
                (n==fields||(cli_kb_cursor(a[fields])&&add_text(q,"cursor",a[fields])));
        }
        case CLI_KB_SOURCE:
            return (n==3||(n==4&&!strcmp(a[3],"text")))&&cli_kb_id(a[0])&&cli_kb_hash(a[1])&&add_text(q,"id",a[0])&&
                add_text(q,"sourceHash",a[1])&&cli_kb_scope(q,a[2],0,0);
        case CLI_KB_EVIDENCE:
            return (n==1||(n==2&&!strcmp(a[1],"text")))&&cli_kb_id(a[0])&&add_text(q,"id",a[0])&&
                add_text(q,"type","derivedFrom");
        case CLI_KB_MOVE:
            return n==2&&cli_kb_id(a[0])&&add_text(q,"id",a[0])&&cli_kb_scope(q,a[1],0,0);
        case CLI_KB_GET:case CLI_KB_READ:case CLI_KB_REINDEX:case CLI_KB_REMOVE:case CLI_KB_EDIT:
            return n==1&&cli_kb_id(a[0])&&add_text(q,"id",a[0]);
        case CLI_KB_SET:
            return n==2&&cli_kb_id(a[0])&&(!strcmp(a[1],"confirmed")||!strcmp(a[1],"proposed")||
                !strcmp(a[1],"rejected"))&&add_text(q,"id",a[0])&&add_text(q,"status",a[1]);
        case CLI_KB_SUBJECT_ADD:
            return n==3&&cli_kb_id(a[0])&&(!strcmp(a[1],"person")||!strcmp(a[1],"shared"))&&
                cli_kb_label(a[2],128)&&add_text(q,"id",a[0])&&add_text(q,"kind",a[1])&&add_text(q,"name",a[2]);
        case CLI_KB_ADD:case CLI_KB_FROM:{
            int from_chat=cmd->action==CLI_KB_FROM,required=from_chat?7:4;
            int independent=!from_chat;
            /* 保留策略只看摘录的末尾参数，原有数字仍是有效期。独立保存也要校验来源。 */
            if(from_chat&&n>required&&(!strcmp(a[n-1],"linked")||!strcmp(a[n-1],"independent"))){
                independent=!strcmp(a[n-1],"independent");
                --n;
            }
            if((n!=required&&n!=required+1)||!cli_kb_id(a[0])||!cli_kb_id(a[1])||
               (strcmp(a[2],"fact")&&strcmp(a[2],"preference")&&strcmp(a[2],"inference")))return 0;
            /* 删除来源聊天会让同一聊天作用域失效。拒绝不可读的独立摘录，不替用户扩大范围。 */
            if(from_chat&&independent&&!strncmp(a[3],"chat:",5)&&!strcmp(a[3]+5,a[4]))return 0;
            if(from_chat&&(!cli_desktop_id(a[4])||!cli_kb_hash(a[6])||!add_text(q,"sourceChat",a[4])||
               !cli_kb_number(q,"sourceSequence",cli_desktop_number(a[5],INT_MAX))||!add_text(q,"sourceHash",a[6])))return 0;
            return cli_kb_scope(q,a[3],1,0)&&add_text(q,"id",a[0])&&add_text(q,"subject",a[1])&&
                add_text(q,"kind",a[2])&&cli_kb_bool(q,"independent",independent)&&
                cli_kb_number(q,"expiresAt",n==required?0:cli_desktop_number(a[required],INT64_MAX));
        }
        case CLI_KB_POLICY:
            return (n==1||n==2)&&cli_desktop_id(a[0])&&add_text(q,"chat",a[0])&&
                (n==1||((!strcmp(a[1],"pause")||!strcmp(a[1],"resume"))&&cli_kb_bool(q,"enabled",!strcmp(a[1],"resume"))));
        case CLI_KB_PAUSE:case CLI_KB_RESUME:
            return n==0&&cli_kb_bool(q,"value",cmd->action==CLI_KB_PAUSE);
        case CLI_KB_ENABLE:{
            if(n!=6||!cli_kb_model(a[0])||!cli_kb_model(a[1])||(strcmp(a[4],"ipv4")&&strcmp(a[4],"ipv6"))||
               (strcmp(a[5],"anonymous")&&strcmp(a[5],"bearer")))return 0;
            int64_t port=cli_desktop_number(a[2],65535),dims=cli_desktop_number(a[3],4096);
            return port>0&&dims>0&&cli_kb_bool(q,"enabled",1)&&add_text(q,"wireModel",a[0])&&
                add_text(q,"version",a[1])&&cli_kb_number(q,"port",port)&&cli_kb_number(q,"dimensions",dims)&&
                cli_kb_bool(q,"ipv6",!strcmp(a[4],"ipv6"))&&cli_kb_bool(q,"requiresBearer",!strcmp(a[5],"bearer"));
        }
        case CLI_KB_DISABLE:return n==0&&cli_kb_bool(q,"enabled",0);
        case CLI_KB_QUOTA:{
            int64_t quota=n==1?cli_desktop_number(a[0],INT64_C(4294967296)):-1;
            return quota>0&&cli_kb_number(q,"bytes",quota);
        }
        default:return n==0;
    }
}

/* 只复制核过类型的标量。graph.get 也能取到证据、关系和片段，
 * knowledge.remove 也能删除其他节点，所以读写两端都必须核对种类。 */
static int cli_kb_integer(Json *v,int64_t minimum,int64_t maximum){
    return json_object_is_type(v,json_type_int)&&json_object_get_int64(v)>=minimum&&
        json_object_get_uint64(v)<=(uint64_t)maximum;
}
static int cli_kb_flag(Json *v){
    return json_object_is_type(v,json_type_boolean);
}
static int cli_kb_fields(Json *out,Json *row,const char *const numbers[],const char *const flags[]){
    for(size_t i=0;numbers&&numbers[i];i++)
        if(!cli_kb_integer(field(row,numbers[i]),0,INT64_MAX)||!copy_field(out,numbers[i],row))return 0;
    for(size_t i=0;flags&&flags[i];i++)
        if(!cli_kb_flag(field(row,flags[i]))||!copy_field(out,flags[i],row))return 0;
    return 1;
}
static int cli_kb_location(Json *out,Json *location){
    static const char *const numbers[]={"documentRevision","startByte","endByte",NULL};
    return cli_kb_id(cli_kb_string(field(location,"document")))&&copy_field(out,"document",location)&&
        cli_kb_fields(out,location,numbers,NULL)&&json_object_get_int64(field(location,"documentRevision"))>0&&
        json_object_get_int64(field(location,"endByte"))<=262144&&
        json_object_get_int64(field(location,"endByte"))>json_object_get_int64(field(location,"startByte"));
}
static int cli_kb_scope_valid(Json *row,int memory){
    Json *scope=field(row,"scope"),*id=field(row,"scopeID");
    return (text_is(scope,"global")&&text_is(id,""))||
        ((text_is(scope,"project")||(memory&&text_is(scope,"chat")))&&desktop_id_value(id));
}
static int cli_kb_memory(Json *out,Json *row,Json *body){
    static const char *const kinds[]={"fact","preference","inference",NULL};
    static const char *const states[]={"proposed","confirmed","rejected",NULL};
    if(!known_value(field(body,"kind"),kinds)||!known_value(field(body,"status"),states)||
       !cli_kb_id(cli_kb_string(field(body,"subject")))||!cli_kb_integer(field(body,"expiresAt"),0,INT64_MAX)||
       !cli_kb_flag(field(row,"independent"))||!copy_field(out,"independent",row)||
       !add_value(out,"assertionKind",json_object_get(field(body,"kind")))||
       !copy_field(out,"status",body)||!copy_field(out,"subject",body)||!copy_field(out,"expiresAt",body))return 0;
    if(text_is(field(row,"sourceChat"),""))return 1;
    return desktop_id_value(field(row,"sourceChat"))&&cli_kb_integer(field(row,"sourceSequence"),0,INT_MAX)&&
        cli_kb_hash(cli_kb_string(field(row,"sourceHash")))&&copy_field(out,"sourceChat",row)&&
        copy_field(out,"sourceSequence",row)&&copy_field(out,"sourceHash",row)&&
        cli_kb_bool(out,"userSource",text_is(field(body,"sourceRole"),"user"));
}
static int cli_kb_node(Json *out,Json *row,const char *owner,const char *kind,int reveal){
    int memory=!strcmp(kind,"memory"),chunk=!strcmp(kind,"chunk");
    Json *body=field(row,"body"),*hash=field(row,"sourceHash");
    const char *text=cli_kb_string(field(body,"text"));
    if(!text_is(field(row,"owner"),owner)||!text_is(field(row,"kind"),kind)||
       !text_is(field(row,"state"),"active")||!cli_kb_id(cli_kb_string(field(row,"id")))||
       !cli_kb_scope_valid(row,memory)||!cli_kb_integer(field(row,"revision"),1,INT64_MAX)||
       !text||!*text||strlen(text)>(memory?4096u:(chunk?2048u:262144u))||!ah_utf8_text(text,strlen(text))||
       !copy_field(out,"id",row)||!copy_field(out,"kind",row)||!copy_field(out,"revision",row)||
       !copy_field(out,"scope",row)||!copy_field(out,"scopeID",row)||!cli_kb_number(out,"bytes",(int64_t)strlen(text)))return 0;
    if(reveal&&!copy_field(out,"text",body))return 0;
    if(memory)return cli_kb_memory(out,row,body);
    if(!cli_kb_hash(cli_kb_string(hash))||!copy_field(out,"sourceHash",row))return 0;
    if(cli_kb_label(cli_kb_string(field(row,"name")),256)&&!copy_field(out,"name",row))return 0;
    if(!chunk){
        char digest[65];
        dc_sha256(text,strlen(text),digest);
        return text_is(hash,digest)&&text_is(field(body,"sha256"),digest);
    }
    Json *location=field(row,"sourceLocation"),*pos=json_object_new_object();
    if(!add_value(out,"sourceLocation",pos)||!cli_kb_location(pos,location)||
       !json_object_equal(field(body,"document"),field(location,"document"))||
       !json_object_equal(field(body,"start"),field(location,"startByte"))||
       !json_object_equal(field(body,"end"),field(location,"endByte"))||
       !json_object_equal(hash,field(body,"sourceHash"))||
       json_object_get_int64(field(body,"end"))-json_object_get_int64(field(body,"start"))!=(int64_t)strlen(text))return 0;
    return !field(row,"relatedTo")||(cli_kb_id(cli_kb_string(field(row,"relatedTo")))&&copy_field(out,"relatedTo",row));
}

static int cli_kb_rows(Json *out,Json *data,Json *q,const char *key,const char *kind,const char *owner){
    static const char *const matches[]={"lexical","semantic","both",NULL};
    Json *rows=field(data,key),*list=json_object_new_array();
    int search=field(q,"query")!=NULL;
    size_t limit=search?20u:(size_t)json_object_get_int(field(q,"limit"));
    if(!add_value(out,key,list)||!json_object_is_type(rows,json_type_array)||json_object_array_length(rows)>limit)return 0;
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        int valid=text_is(field(q,"scope"),"all")||(search&&text_is(field(row,"scope"),"global"))||
            (json_object_equal(field(q,"scope"),field(row,"scope"))&&json_object_equal(field(q,"scopeID"),field(row,"scopeID")));
        if(!valid||!item||!cli_kb_node(item,row,owner,kind,0)||
           (search&&!strcmp(kind,"memory")&&!text_is(field(item,"status"),"confirmed"))||
           (field(row,"match")&&(!known_value(field(row,"match"),matches)||!copy_field(item,"match",row)))||
           json_object_array_add(list,item)){json_object_put(item);return 0;}
    }
    return 1;
}
static int cli_kb_page(Json *out,Json *data,Json *q,int memory,const char *owner,int local){
    int search=field(q,"query")!=NULL;
    const char *kind=memory?"memory":search?"chunk":"document";
    if(!cli_kb_rows(out,data,q,"rows",kind,owner))return 0;
    Json *next=field(data,"next");
    if(!search){
        return cli_kb_integer(next,json_object_get_int64(field(q,"after")),INT64_MAX)&&
            cli_kb_flag(field(data,"hasMore"))&&copy_field(out,"hasMore",data)&&copy_field(out,"next",data)&&
            (!json_object_get_boolean(field(data,"hasMore"))||
             json_object_get_int64(next)>json_object_get_int64(field(q,"after")));
    }
    if(!cli_kb_rows(out,data,q,"related",kind,owner))return 0;
    if(field(data,"semantic")){
        static const char *const flags[]={"lexicalPartial","vectorPartial","resultPartial","indexing",NULL};
        return local&&!next&&text_is(field(data,"semantic"),"used")&&cli_kb_fields(out,data,NULL,flags)&&
            add_text(out,"retrieval","hybrid");
    }
    return add_text(out,"retrieval",local?"lexical_fallback":"lexical")&&
        (!next||(cli_kb_cursor(cli_kb_string(next))&&copy_field(out,"next",data)));
}

static int cli_kb_directory(Json *out,Json *rows,int subjects){
    Json *list=json_object_new_array();
    if(!add_value(out,subjects?"subjects":"collections",list)||!json_object_is_type(rows,json_type_array))return 0;
    if(!subjects){
        Json *global=json_object_new_object();
        if(!cli_kb_scope(global,"global",0,0)||json_object_array_add(list,global)){json_object_put(global);return 0;}
    }
    for(size_t i=0;i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*item=json_object_new_object();
        const char *id=cli_kb_string(field(row,"id"));
        int valid=subjects?(cli_kb_id(id)&&(text_is(field(row,"kind"),"person")||text_is(field(row,"kind"),"shared"))&&
            copy_field(item,"id",row)&&copy_field(item,"kind",row)):
            (cli_desktop_id(id)&&add_text(item,"scope","project")&&add_text(item,"scopeID",id));
        if(!valid||(cli_kb_label(cli_kb_string(field(row,"name")),256)&&!copy_field(item,"name",row))||
           json_object_array_add(list,item)){json_object_put(item);return 0;}
    }
    return 1;
}

typedef struct {
    const cli_desktop_target *target;
    Json *identity;
    dc_identity_catalog *catalog;
    dc_store *store;
    char binding[71];
    char *token;
    int code;
    const char *error;
} cli_kb_host;

static void cli_kb_release(cli_kb_host *h){
    dc_close(h->store);h->store=NULL;
    dc_identity_close(h->catalog);h->catalog=NULL;
}
static int cli_kb_fail(cli_kb_host *h,int code,const char *error){
    h->code=code;h->error=error;return 0;
}
static int cli_kb_current(cli_kb_host *h){
    return same_identity(h->target,h->identity)||
        cli_kb_fail(h,69,CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1);
}
static int cli_kb_acquire(cli_kb_host *h){
    if(!h->store)h->store=cli_desktop_acquire(h->target,h->identity,&h->catalog);
    if(!h->store)return cli_kb_fail(h,69,CLI_ORIGINAL_notice_desktop_writer_unavailable_identi_3131223e);
    if(dc_identity_access_error(h->store,h->target->expected))
        return cli_kb_fail(h,69,CLI_ORIGINAL_notice_knowledge_store_not_bound_7f8c7771);
    return 1;
}
static int cli_kb_success(Json *response){
    Json *ok=field(response,"ok");
    return cli_kb_flag(ok)&&json_object_get_boolean(ok)&&field(response,"data");
}
static Json *cli_kb_checked(cli_kb_host *h,Json *response){
    Json *data=NULL,*reason=field(response,"error");
    if(cli_kb_success(response))data=json_object_get(field(response,"data"));
    else if(text_is(reason,"identity_access_denied")||text_is(reason,"identity_not_bound")||
            text_is(reason,"identity_storage_error"))cli_kb_fail(h,69,CLI_ORIGINAL_notice_knowledge_identity_unavailable_mi_bee64366);
    else if(text_is(reason,"revision_conflict")||text_is(reason,"revision_conflict_or_storage_error")||
            text_is(reason,"document_conflict_or_storage_error")||text_is(reason,"memory_conflict_or_storage_error"))
        cli_kb_fail(h,69,CLI_ORIGINAL_notice_knowledge_item_changed_could_edd4c389);
    else if(text_is(reason,"invalid_search_cursor")||text_is(reason,"stale_search_cursor"))
        cli_kb_fail(h,1,CLI_ORIGINAL_notice_knowledge_search_changed_cursor_7a2d8063);
    else if(text_is(reason,"knowledge_source_changed")||text_is(reason,"memory_source_changed")||
            text_is(reason,"memory_source_paused")||text_is(reason,"memory_source_missing"))
        cli_kb_fail(h,1,CLI_ORIGINAL_notice_knowledge_source_changed_unavaila_b154e712);
    else cli_kb_fail(h,1,CLI_ORIGINAL_notice_knowledge_request_failed_check_8c131bc9);
    json_object_put(response);
    return data;
}
static char *cli_kb_request(void *context,int vector,const char *wire){
    cli_kb_host *h=context;
    if(!wire||!h->store||dc_identity_access_error(h->store,h->target->expected))return NULL;
    return vector?dc_knowledge_vector_call(h->store,wire):dc_identity_knowledge_call(h->store,h->target->expected,wire);
}
static void cli_kb_free(void *context,char *response){
    (void)context;
    dc_free(response);
}
static Json *cli_kb_call(cli_kb_host *h,int vector,const char *wire){
    return cli_kb_checked(h,desktop_response(cli_kb_request(h,vector,wire)));
}
static Json *cli_kb_view(cli_kb_host *h,const char *wire,int projects){
    /* GUI 正在运行时仍走独立的只读连接。拒绝、忙或无响应均不升级到写者。 */
    const char *directory=cli_kb_string(field(h->identity,"directory"));
    char *raw=projects?dc_read_identity_view(directory,h->target->expected,wire):
        dc_read_identity_knowledge(directory,h->target->expected,wire);
    return cli_kb_checked(h,desktop_response(raw));
}
static int cli_kb_local_valid(Json *settings){
    Json *bearer=field(settings,"requiresBearer");
    return cli_kb_flag(field(settings,"enabled"))&&cli_kb_integer(field(settings,"epoch"),0,INT64_MAX)&&
        (!bearer||cli_kb_flag(bearer))&&
        ((!json_object_get_boolean(field(settings,"enabled"))&&!field(settings,"wireModel")&&
          !field(settings,"version")&&!field(settings,"port")&&!field(settings,"dimensions")&&
          !field(settings,"generation")&&!field(settings,"ipv6")&&!bearer)||
         (cli_kb_model(cli_kb_string(field(settings,"wireModel")))&&cli_kb_model(cli_kb_string(field(settings,"version")))&&
          cli_kb_integer(field(settings,"port"),1,65535)&&cli_kb_integer(field(settings,"dimensions"),1,4096)&&
          cli_kb_integer(field(settings,"generation"),1,INT64_MAX)&&cli_kb_flag(field(settings,"ipv6"))));
}
static int cli_kb_usage(Json *out,Json *usage){
    static const char *const numbers[]={"bytes","quota",NULL},*const flags[]={"overQuota",NULL};
    return cli_kb_fields(out,usage,numbers,flags)&&cli_kb_integer(field(usage,"quota"),1,INT64_C(4294967296));
}
/* 仅供设置展示。拒绝任意向量子操作，持锁读失败也不尝试打开写者。 */
static Json *cli_kb_settings_reader(dc_store *store,Json *request){
    if(!text_is(field(request,"op"),"local.settings")||json_object_object_length(request)!=1||
       !dc_reader_snapshot_begin(store))return NULL;
    Json *result=dc_vector_local_overview(store->db);
    if(!dc_reader_snapshot_end(store)){json_object_put(result);return NULL;}
    return result;
}
static int cli_kb_configuration(Json *out,Json *settings,Json *q){
    if(!cli_kb_local_valid(settings))return 0;
    static const char *const names[]={"enabled","epoch","wireModel","version","dimensions","generation","port",
                                      "ipv6","requiresBearer",NULL};
    for(size_t i=0;names[i];i++){
        Json *expected=field(q,names[i]);
        if(expected&&!json_object_equal(expected,field(settings,names[i])))return 0;
        if(field(settings,names[i])&&!copy_field(out,names[i],settings))return 0;
    }
    return 1;
}
static int cli_kb_queue(Json *out,Json *queue,cli_kb_action action){
    static const char *const numbers[]={"scanAfter","scanUntil","pending",NULL};
    static const char *const flags[]={"paused","hasMorePending",NULL};
    /* 关闭本地嵌入后队列仍可登记资料。队列的 enabled 不代表允许发请求。 */
    Json *enabled=field(queue,"enabled");
    return cli_kb_flag(enabled)&&cli_kb_bool(out,"enrolled",json_object_get_boolean(enabled))&&
        cli_kb_fields(out,queue,numbers,flags)&&cli_kb_integer(field(queue,"pending"),0,64)&&
        (action!=CLI_KB_REBUILD||(json_object_get_boolean(enabled)&&!json_object_get_int64(field(queue,"scanAfter"))))&&
        ((action!=CLI_KB_PAUSE&&action!=CLI_KB_RESUME)||
         json_object_get_boolean(field(queue,"paused"))==(action==CLI_KB_PAUSE));
}

#ifdef __APPLE__
/* 正文可来自文件或管道。只从前台控制终端读取新确认，正文中的 yes 不构成授权。 */
static int cli_kb_edit_approval(void){
    char path[1024];
    struct stat prompt,input;
    if(tcgetpgrp(STDERR_FILENO)!=getpgrp()||ttyname_r(STDERR_FILENO,path,sizeof path))return 0;
    int tty=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NOCTTY);
    if(tty<0)return 0;
    char answer[16];
    int ok=0;
    if(!fstat(tty,&input)&&!fstat(STDERR_FILENO,&prompt)&&input.st_rdev==prompt.st_rdev&&
       tcgetpgrp(tty)==getpgrp()&&
       !tcflush(tty,TCIFLUSH)&&fputs(" [y/N] ",stderr)>=0&&!fflush(stderr)&&!ferror(stderr)){
        ssize_t n=read(tty,answer,sizeof answer);
        ok=tcgetpgrp(tty)==getpgrp()&&((n==2&&!memcmp(answer,"y\n",2))||
                                       (n==4&&!memcmp(answer,"yes\n",4)));
    }
    close(tty);
    return ok;
}
#endif

static int cli_kb_confirm(cli_kb_host *h,const cli_kb_command *cmd,Json *q,Json *settings){
    if(cmd->action==CLI_KB_EDIT&&!(cmd->flags&CLI_KB_STDIN)){
        /* 保留交互式单行编辑，管道正文已在进入确认流程前校验。 */
        char line[4098];
        fputs(CLI_UI(label_enter_replacement_text_one_a46e60ac),stderr);fflush(stderr);
        if(!fgets(line,sizeof line,stdin)||!strchr(line,'\n'))return cli_kb_fail(h,64,CLI_ORIGINAL_notice_invalid_replacement_text_1b268d6b);
        line[strcspn(line,"\n")]=0;
        if(!cli_kb_query_text(line)||!add_text(q,"text",line))return cli_kb_fail(h,64,CLI_ORIGINAL_notice_invalid_replacement_text_1b268d6b);
    }
    fprintf(stderr,CLI_UI(label_identity_knowledge_d6cfe067),h->target->expected,cmd->name);
    static const char *const args[]={"id","revision","scope","scopeID","chat","status","enabled","bytes","kind","name",NULL};
    for(size_t i=0;args[i];i++){
        Json *v=field(q,args[i]);
        if(v&&!text_is(v,"")){
            fprintf(stderr," %s=",args[i]);
            print_review_arguments(json_object_get_string(v));
        }
    }
    if(cmd->action==CLI_KB_ENABLE)settings=q;
    if(settings&&json_object_get_boolean(field(settings,"enabled"))){
        fprintf(stderr,CLI_UI(label_loopback_model_9adb945d),json_object_get_boolean(field(settings,"ipv6"))?"[::1]":"127.0.0.1",
                json_object_get_int(field(settings,"port")));
        print_review_arguments(json_object_get_string(field(settings,"wireModel")));
        fputs(CLI_UI(label_version_256a533a),stderr);print_review_arguments(json_object_get_string(field(settings,"version")));
        fprintf(stderr,CLI_UI(label_dimensions_34670033),json_object_get_int(field(settings,"dimensions")),
                json_object_get_boolean(field(settings,"requiresBearer"))?"bearer":"anonymous CLI access");
    }
    if(cmd->flags&CLI_KB_BEARER)fputs(CLI_UI(label_use_the_saved_embedding_b0044301),stderr);
    switch(cmd->action){
        case CLI_KB_READ:case CLI_KB_SOURCE:fputs(CLI_UI(label_print_this_item_private_6758b539),stderr);break;
        case CLI_KB_EVIDENCE:fputs(CLI_UI(label_print_this_memory_saved_cebd868a),stderr);break;
        case CLI_KB_REMOVE:fputs(CLI_UI(label_remove_this_item_from_88b6d9ca),stderr);break;
        case CLI_KB_MOVE:fputs(CLI_UI(label_change_visibility_for_this_fc237233),stderr);break;
        case CLI_KB_ENABLE:fputs(CLI_UI(label_new_binding_clears_old_df73c2bf),stderr);break;
        case CLI_KB_RESUME:case CLI_KB_REBUILD:fputs(CLI_UI(label_allow_hosts_process_the_31c3623d),stderr);break;
        case CLI_KB_SEARCH:fputs(CLI_UI(label_send_this_search_query_f2eebb6e),stderr);break;
        case CLI_KB_TICK:fputs(CLI_UI(label_process_one_queued_entry_0353be66),stderr);break;
        case CLI_KB_EDIT:fputs(CLI_UI(label_replace_the_memory_text_a1e0cd43),stderr);break;
        case CLI_KB_SET:fputs(CLI_UI(label_change_whether_this_memory_5c3bac1b),stderr);break;
        case CLI_KB_SWEEP:fputs(CLI_UI(label_remove_stale_vectors_one_9d571bcf),stderr);break;
        default:fputs(CLI_UI(label_apply_this_knowledge_change_f5379556),stderr);break;
    }
#ifdef __APPLE__
    if(cmd->action==CLI_KB_EDIT&&(cmd->flags&CLI_KB_STDIN))
        return cli_kb_edit_approval()||cli_kb_fail(h,1,CLI_ORIGINAL_notice_knowledge_change_declined_da1d17d4);
#endif
    return apply_confirmed()||cli_kb_fail(h,1,CLI_ORIGINAL_notice_knowledge_change_private_access_4859cf97);
}

/* 查询由宿主授权后才给出绑定。索引与查询只借用本次确认的专用凭据，
 * 不接受命令行、环境变量或聊天供应商密钥。调用结束即清除。 */
static int cli_kb_credential(void *context,const char *model,const char **token){
    cli_kb_host *h=context;
    *token=NULL;
#if defined(__APPLE__)
    const char *directory=cli_kb_string(field(h->identity,"directory"));
    if(!directory||!model||!h->binding[0]||strcmp(h->binding,model)||h->token)return 0;
    dc_model_vault vault={.user=(void *)directory,.load=cli_desktop_owner_macos_embedding_load};
    if(!vault.load(vault.user,model,&h->token)||!h->token||!*h->token)return 0;
    *token=h->token;
    return 1;
#else
    (void)h;(void)model;
    return 0;
#endif
}
static const dc_index_callbacks cli_kb_callbacks={.request=cli_kb_request,.release=cli_kb_free};
static int cli_kb_tick(cli_kb_host *h,Json *out){
    dc_embed_result transport=DC_EMBED_OK;
    const char *token=NULL;
    if(h->binding[0]&&!cli_kb_credential(h,h->binding,&token))
        return cli_kb_fail(h,1,CLI_ORIGINAL_notice_embedding_credential_unavailable_e81ae6a4);
    dc_index_tick_result result=dc_local_index_tick(&cli_kb_callbacks,h,token,&transport);
    const char *label=NULL;
    switch(result){
        case DC_INDEX_IDLE:label="idle";break;
        case DC_INDEX_SEEDED:label="seeded";break;
        case DC_INDEX_PUBLISHED:label="published";break;
        case DC_INDEX_REMOVED:label="removed";break;
        case DC_INDEX_PAUSED:label="paused";break;
        case DC_INDEX_QUOTA:return cli_kb_fail(h,1,CLI_ORIGINAL_notice_local_vector_quota_exceeded_c721069f);
        case DC_INDEX_EMBED_FAILED:return cli_kb_fail(h,1,CLI_ORIGINAL_notice_loopback_embedding_failed_pending_c345b31a);
        default:return cli_kb_fail(h,1,CLI_ORIGINAL_notice_local_index_unavailable_changed_61b2f9a6);
    }
    return transport==DC_EMBED_OK&&add_text(out,"step",label);
}
static int cli_kb_prepare(cli_kb_host *h,const cli_kb_command *cmd,Json *q){
    Json *settings=NULL,*current=NULL;
    int ok=1;
    /* 调整绑定可能清空旧向量，不能在用户确认期间覆盖另一写者刚保存的配置。
     * 配额另有独立状态。等待用户输入时既不持有目录租约，也不持有数据仓租约。 */
    const char *snapshot=NULL;
    if(cmd->action==CLI_KB_QUOTA)snapshot="{\"op\":\"usage\"}";
    else if((cmd->flags&(CLI_KB_LOOPBACK|CLI_KB_VECTOR))||cmd->action==CLI_KB_PAUSE||
            cmd->action==CLI_KB_RESUME||cmd->action==CLI_KB_REBUILD)snapshot="{\"op\":\"local.settings\"}";
    if(snapshot){
        if(!cli_kb_acquire(h))return 0;
        settings=cli_kb_call(h,1,snapshot);
        cli_kb_release(h);
        ok=cmd->action==CLI_KB_QUOTA?cli_kb_integer(field(settings,"quota"),1,INT64_C(4294967296)):
            cli_kb_local_valid(settings);
        if(ok&&(cmd->flags&CLI_KB_LOOPBACK)){
            int enabled=json_object_get_boolean(field(settings,"enabled"));
            int bearer=json_object_get_boolean(field(settings,"requiresBearer"));
            if(cmd->flags&CLI_KB_BEARER){
                const char *binding=cli_kb_string(field(settings,"model"));
                if(!enabled||!bearer||!binding||strncmp(binding,"local/",6)||!cli_kb_hash(binding+6))
                    ok=cli_kb_fail(h,1,CLI_ORIGINAL_notice_enabled_bearer_loopback_index_46f9911a);
                else memcpy(h->binding,binding,sizeof h->binding);
            }else if(!enabled||bearer)
                ok=cli_kb_fail(h,1,CLI_ORIGINAL_notice_enabled_anonymous_loopback_index_595f24ea);
        }
    }
    if(ok)ok=cli_kb_current(h)&&cli_kb_confirm(h,cmd,q,cmd->action==CLI_KB_QUOTA?NULL:settings)&&cli_kb_current(h);
    if(ok&&settings){
        ok=cli_kb_acquire(h);
        if(ok){
            current=cli_kb_call(h,1,snapshot);
            ok=current&&(json_object_equal(current,settings)||cli_kb_fail(h,69,CLI_ORIGINAL_notice_index_settings_changed_during_11929f7d));
        }
    }
    json_object_put(current);json_object_put(settings);
    return ok;
}

/* 写者持锁后再次检查版本和可见性。底层 graph.get 只返回当前仍可见的节点。 */
static Json *cli_kb_lookup(cli_kb_host *h,Json *q){
    Json *lookup=json_object_new_object(),*result=NULL;
    if(add_text(lookup,"op","graph.get")&&copy_field(lookup,"id",q))
        result=desktop_response(cli_kb_request(h,0,json_object_to_json_string_ext(lookup,JSON_C_TO_STRING_PLAIN)));
    json_object_put(lookup);
    return result;
}
static int cli_kb_matches(Json *row,Json *q,const char *const fields[]){
    for(size_t i=0;fields[i];i++)
        if(!field(q,fields[i])||!json_object_equal(field(row,fields[i]),field(q,fields[i])))return 0;
    return 1;
}
/* 只核对记忆指向的单条原文证据。两次只读之间写者可能修改或删除记忆，
 * 因而最后重读主体、修订与来源。保留的引文不意味着原聊天今天仍然存在。 */
static int cli_kb_quotation(Json *out,Json *memory,Json *neighbors,int reveal){
    static const char *const keys[]={"owner","sourceChat","sourceSequence","sourceHash","scope","scopeID",NULL};
    if(!json_object_is_type(neighbors,json_type_array))return 0;
    int linked=!text_is(field(memory,"sourceChat"),"");
    if(json_object_array_length(neighbors)!=(size_t)linked||!cli_kb_bool(out,"linked",linked))return 0;
    if(!linked)return !reveal&&cli_kb_bool(out,"hasQuote",0);
    Json *node=json_object_array_get_idx(neighbors,0),*body=field(node,"body"),*saved=field(memory,"body");
    if(!text_is(field(node,"kind"),"evidence")||!text_is(field(node,"state"),"active")||
       !cli_kb_matches(node,memory,keys)||!json_object_equal(field(body,"chat"),field(memory,"sourceChat"))||
       !json_object_equal(field(body,"sequence"),field(memory,"sourceSequence"))||
       !json_object_equal(field(body,"sourceHash"),field(memory,"sourceHash"))||
       !json_object_equal(field(body,"scope"),field(memory,"scope"))||
       !json_object_equal(field(body,"scopeID"),field(memory,"scopeID"))||
       !cli_kb_string(field(body,"role"))||!json_object_equal(field(body,"role"),field(saved,"sourceRole")))return 0;
    Json *quote=field(body,"quote"),*omitted=field(saved,"sourceQuoteOmitted");
    if(!quote)return !reveal&&!field(saved,"sourceQuote")&&cli_kb_flag(omitted)&&
        json_object_get_boolean(omitted)&&cli_kb_bool(out,"hasQuote",0);
    const char *text=cli_kb_string(quote);
    if(!text||omitted||strlen(text)>8192||!ah_utf8_text(text,strlen(text))||
       !json_object_equal(quote,field(saved,"sourceQuote")))return 0;
    char digest[65];
    dc_sha256(text,strlen(text),digest);
    return text_is(field(memory,"sourceHash"),digest)&&cli_kb_bool(out,"hasQuote",1)&&
        (!reveal||((text_is(field(body,"role"),"user")||text_is(field(body,"role"),"assistant"))&&
                   add_text(out,"text",text)));
}
static int cli_kb_evidence(cli_kb_host *h,Json *out,Json *q,Json *neighbors,int reveal){
    Json *lookup=json_object_new_object(),*memory=NULL;
    if(add_text(lookup,"op","graph.get")&&copy_field(lookup,"id",q))
        memory=cli_kb_view(h,json_object_to_json_string_ext(lookup,JSON_C_TO_STRING_PLAIN),0);
    int ok=memory&&json_object_equal(field(memory,"id"),field(q,"id"))&&
        cli_kb_node(out,memory,h->target->expected,"memory",0);
    if(ok&&!json_object_equal(field(memory,"revision"),field(q,"revision")))
        ok=cli_kb_fail(h,69,CLI_ORIGINAL_notice_knowledge_revision_changed_refres_c3acb9cf);
    if(ok&&!cli_kb_quotation(out,memory,neighbors,reveal))
        ok=cli_kb_fail(h,1,CLI_ORIGINAL_notice_saved_memory_source_quotation_51501396);
    json_object_put(lookup);json_object_put(memory);
    return ok;
}
/* 图谱只投影标识、范围与版本。正文、引文和源聊天仍需经过各自的读取入口。 */
static int cli_kb_graph_node(Json *out,Json *row,const char *owner){
    static const char *const kinds[]={"document","chunk","memory","evidence","relationship",NULL};
    static const char *const keys[]={"id","kind","scope","scopeID","revision",NULL};
    int memory=text_is(field(row,"kind"),"memory");
    if(!out||!text_is(field(row,"owner"),owner)||!text_is(field(row,"state"),"active")||
       !known_value(field(row,"kind"),kinds)||!cli_kb_graph_id(cli_kb_string(field(row,"id")))||
       !cli_kb_scope_valid(row,memory||text_is(field(row,"kind"),"evidence"))||
       !cli_kb_integer(field(row,"revision"),1,INT64_MAX))return 0;
    for(size_t i=0;keys[i];i++)if(!copy_field(out,keys[i],row))return 0;
    Json *body=field(row,"body");
    if(text_is(field(row,"kind"),"relationship"))
        return text_is(field(row,"scope"),"global")&&
            cli_kb_graph_id(cli_kb_string(field(body,"source")))&&copy_field(out,"source",body)&&
            cli_kb_graph_id(cli_kb_string(field(body,"target")))&&copy_field(out,"target",body)&&
            cli_kb_graph_id(cli_kb_string(field(body,"type")))&&add_value(out,"relationType",json_object_get(field(body,"type")));
    return !memory||(cli_kb_graph_id(cli_kb_string(field(body,"subject")))&&copy_field(out,"subject",body));
}
static int cli_kb_graph_edge(Json *root,Json *row,Json *type){
    static const char *const scope[]={"scope","scopeID",NULL};
    static const char *const source[]={"sourceChat","sourceSequence","sourceHash",NULL};
    if(!cli_kb_matches(row,root,scope))return 0;
    /* 历史库可能有跨文档的多余边，不能仅凭一条边把片段归给另一个文档。 */
    if(text_is(type,"partOf"))
        return text_is(field(root,"kind"),"chunk")&&text_is(field(row,"kind"),"document")&&
            json_object_equal(field(field(root,"body"),"document"),field(row,"id"))&&
            json_object_equal(field(root,"sourceHash"),field(row,"sourceHash"));
    if(text_is(type,"derivedFrom"))
        return text_is(field(root,"kind"),"memory")&&text_is(field(row,"kind"),"evidence")&&
            !text_is(field(root,"sourceChat"),"")&&cli_kb_matches(row,root,source);
    return 1;
}
static void cli_kb_graph_cursor(const char *digest,size_t offset,char cursor[65]){
    char basis[96];
    snprintf(basis,sizeof basis,"%s:%zu",digest,offset);
    dc_sha256(basis,strlen(basis),cursor);
}
/* 底层只提供有序的前一百个目标。游标绑定当前身份、根、边类型及全部可见
 * 目标的元数据，删除或移动后拒绝旧页，不向底层传递自定义分页参数。 */
static int cli_kb_graph_page(cli_kb_host *h,Json *q,Json *out,Json *root,Json *neighbors){
    if(!json_object_is_type(neighbors,json_type_array)||json_object_array_length(neighbors)>100)return 0;
    /* 入边把方向纳入分页快照。保留旧出边的字段、顺序和游标计算。 */
    int incoming=text_is(field(q,"op"),"graph.incoming");
    if(incoming&&!add_text(out,"direction","incoming"))return 0;
    Json *rows=json_object_new_array();
    if(!add_value(out,"rows",rows)||!copy_field(out,"type",q))return 0;
    size_t count=json_object_array_length(neighbors);
    const char *previous="";
    for(size_t i=0;i<count;i++){
        Json *row=json_object_array_get_idx(neighbors,i);
        const char *id=cli_kb_string(field(row,"id"));
        if(!id||strcmp(previous,id)>=0||!text_is(field(row,"owner"),h->target->expected))return 0;
        previous=id;
        if(!cli_kb_graph_edge(incoming?row:root,incoming?root:row,field(q,"type")))continue;
        Json *node=json_object_new_object();
        if(!cli_kb_graph_node(node,row,h->target->expected)||json_object_array_add(rows,node)){
            json_object_put(node);return 0;
        }
    }
    const char *snapshot=json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN);
    if(!snapshot)return 0;
    char digest[65],next[65];
    dc_sha256(snapshot,strlen(snapshot),digest);
    size_t total=json_object_array_length(rows),start=0,limit=(size_t)json_object_get_int(field(q,"limit"));
    Json *cursor=field(q,"cursor");
    if(cursor){
        for(start=1;start<total;start++){
            cli_kb_graph_cursor(digest,start,next);
            if(text_is(cursor,next))break;
        }
        if(start>=total)return cli_kb_fail(h,1,CLI_ORIGINAL_notice_graph_changed_cursor_invalid_b18e15cb);
    }
    int more=total>start+limit;
    if(more){
        cli_kb_graph_cursor(digest,start+limit,next);
        if(!add_text(out,"next",next)||json_object_array_del_idx(rows,start+limit,total-start-limit))return 0;
    }
    if(start&&json_object_array_del_idx(rows,0,start))return 0;
    return cli_kb_bool(out,"hasMore",more)&&cli_kb_number(out,"hostLimit",100)&&
        cli_kb_bool(out,"hostLimitReached",count==100);
}
static int cli_kb_graph_read(cli_kb_host *h,Json *q,Json *out){
    Json *request=json_object_new_object(),*root=NULL,*neighbors=NULL,*current=NULL;
    int ok=add_text(request,"op","graph.get")&&copy_field(request,"id",q);
    if(ok)root=cli_kb_view(h,json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN),0);
    ok=root&&json_object_equal(field(root,"id"),field(q,"id"))&&cli_kb_graph_node(out,root,h->target->expected);
    if(ok&&field(q,"type")){
        ok=copy_field(request,"op",q)&&copy_field(request,"type",q);
        if(ok)neighbors=cli_kb_view(h,json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN),0);
        /* 两次独立只读不共用事务。输出前核对根节点仍在原作用域及版本。 */
        json_object_object_del(request,"type");
        if(neighbors&&add_text(request,"op","graph.get"))
            current=cli_kb_view(h,json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN),0);
        ok=current&&json_object_equal(root,current)&&cli_kb_graph_page(h,q,out,root,neighbors);
    }
    json_object_put(current);json_object_put(neighbors);json_object_put(root);json_object_put(request);
    return ok;
}
static int cli_kb_before(cli_kb_host *h,const cli_kb_command *cmd,Json *q,const char *kind){
    if(cmd->action==CLI_KB_SUBJECT_ADD){
        Json *subjects=cli_kb_call(h,0,"{\"op\":\"memory.subjects\"}");
        int ok=json_object_is_type(subjects,json_type_array)&&!row_by_id(subjects,cli_kb_string(field(q,"id")));
        json_object_put(subjects);
        return ok||cli_kb_fail(h,69,CLI_ORIGINAL_notice_memory_subject_already_exists_55c18ae0);
    }
    if(!(cmd->flags&CLI_KB_REV))return 1;
    Json *row=cli_kb_checked(h,cli_kb_lookup(h,q));
    if(!row)return 0;
    /* 先验证完整可见条目。否则宿主可能已经更新损坏的记忆，才在结果投影时发现问题。 */
    Json *checked=json_object_new_object();
    int ok=checked&&cli_kb_node(checked,row,h->target->expected,kind,0)&&
        json_object_equal(field(row,"id"),field(q,"id"));
    if(ok&&!json_object_equal(field(row,"revision"),field(q,"revision")))
        ok=cli_kb_fail(h,69,CLI_ORIGINAL_notice_knowledge_revision_changed_refres_c3acb9cf);
    if(ok&&cmd->action==CLI_KB_EDIT)ok=copy_field(q,"status",checked);
    json_object_put(checked);json_object_put(row);
    return ok;
}

static int cli_kb_project(cli_kb_host *h,const cli_kb_command *cmd,Json *q,Json *data,Json *out){
    const char *principal=h->target->expected;
    int memory=!!(cmd->flags&CLI_KB_MEMORY);
    Json *revision=field(q,"revision"),*body=field(data,"body");
    static const char *const scope[]={"scope","scopeID",NULL};
    switch(cmd->action){
        case CLI_KB_COLLECTIONS:case CLI_KB_SUBJECTS:
            return cli_kb_directory(out,data,cmd->action==CLI_KB_SUBJECTS);
        case CLI_KB_LIST:case CLI_KB_SEARCH:
            return cli_kb_page(out,data,q,memory,principal,cmd->flags&CLI_KB_LOOPBACK);
        case CLI_KB_EVIDENCE:
            return cli_kb_evidence(h,out,q,data,cmd->flags&CLI_KB_TERMINAL);
        case CLI_KB_SOURCE:{
            const char *chunk=cli_kb_string(field(data,"text"));
            return cli_kb_location(out,data)&&json_object_equal(field(q,"sourceHash"),field(data,"sourceHash"))&&
                chunk&&ah_utf8_text(chunk,strlen(chunk))&&
                (int64_t)strlen(chunk)==json_object_get_int64(field(data,"endByte"))-json_object_get_int64(field(data,"startByte"))&&
                copy_field(out,"sourceHash",data)&&copy_field(out,"id",q)&&copy_field(out,"revision",q)&&
                (!(cmd->flags&CLI_KB_TERMINAL)||copy_field(out,"text",data));
        }
        case CLI_KB_REMOVE:{
            Json *after=cli_kb_lookup(h,q);
            int removed=cli_kb_flag(field(after,"ok"))&&!json_object_get_boolean(field(after,"ok"))&&
                text_is(field(after,"error"),"knowledge_not_found");
            json_object_put(after);
            return removed&&copy_field(out,"id",q)&&copy_field(out,"revision",q)&&cli_kb_bool(out,"removed",1);
        }
        case CLI_KB_SUBJECT_ADD:{
            static const char *const keys[]={"id","name","kind",NULL};
            Json *subjects=cli_kb_call(h,0,"{\"op\":\"memory.subjects\"}");
            Json *saved=row_by_id(subjects,cli_kb_string(field(q,"id")));
            int ok=saved&&cli_kb_matches(saved,q,keys)&&copy_field(out,"id",q)&&copy_field(out,"kind",q)&&copy_field(out,"name",q);
            json_object_put(subjects);return ok;
        }
        case CLI_KB_POLICY:
            return cli_kb_flag(field(data,"enabled"))&&(!field(q,"enabled")||json_object_equal(field(data,"enabled"),field(q,"enabled")))&&
                copy_field(out,"chat",q)&&copy_field(out,"enabled",data);
        case CLI_KB_QUEUE:case CLI_KB_PAUSE:case CLI_KB_RESUME:case CLI_KB_REBUILD:case CLI_KB_TICK:
            return cli_kb_queue(out,data,cmd->action);
        case CLI_KB_SETTINGS:
            return cli_kb_configuration(out,field(data,"settings"),q)&&cli_kb_usage(out,data);
        case CLI_KB_ENABLE:case CLI_KB_DISABLE:{
            if(!cli_kb_configuration(out,data,q))return 0;
            Json *usage=cli_kb_call(h,1,"{\"op\":\"usage\"}");
            int ok=usage&&cli_kb_usage(out,usage);
            json_object_put(usage);
            return ok;
        }
        case CLI_KB_QUOTA:
            return cli_kb_usage(out,data)&&json_object_equal(field(data,"quota"),field(q,"bytes"));
        case CLI_KB_SWEEP:{
            static const char *const counts[]={"visited","removed","after",NULL};
            return cli_kb_fields(out,data,counts,NULL)&&json_object_get_int64(field(data,"visited"))<=32&&
                json_object_get_int64(field(data,"removed"))<=json_object_get_int64(field(data,"visited"));
        }
        default:break;
    }
    if(!json_object_equal(field(data,"id"),field(q,"id"))||
       !cli_kb_node(out,data,principal,memory?"memory":"document",cmd->action==CLI_KB_READ))return 0;
    if(revision){
        int changed=cmd->action==CLI_KB_SET||cmd->action==CLI_KB_EDIT||cmd->action==CLI_KB_MOVE;
        if(json_object_get_int64(field(data,"revision"))-changed!=json_object_get_int64(revision))
            return cli_kb_fail(h,69,CLI_ORIGINAL_notice_knowledge_revision_changed_refres_c3acb9cf);
    }
    if(field(q,"scope")&&!cli_kb_matches(data,q,scope))return 0;
    if(field(q,"text")&&!json_object_equal(field(q,"text"),field(body,"text")))return 0;
    if(field(q,"status")&&!json_object_equal(field(q,"status"),field(body,"status")))return 0;
    if(cmd->action==CLI_KB_IMPORT)return json_object_equal(field(q,"name"),field(data,"name"));
    if(cmd->action==CLI_KB_ADD||cmd->action==CLI_KB_FROM){
        static const char *const assertion[]={"subject","kind","expiresAt",NULL};
        static const char *const source[]={"sourceChat","sourceSequence","sourceHash",NULL};
        return text_is(field(body,"status"),"proposed")&&cli_kb_matches(body,q,assertion)&&
            json_object_equal(field(data,"independent"),field(q,"independent"))&&
            (cmd->action!=CLI_KB_FROM||cli_kb_matches(data,q,source));
    }
    return 1;
}
static int cli_kb_execute(cli_kb_host *h,const cli_kb_command *cmd,Json *q,Json *out){
    Json *data=NULL;
    if(!(cmd->flags&CLI_KB_VIEW)&&(!cli_kb_acquire(h)||
       !cli_kb_before(h,cmd,q,(cmd->flags&CLI_KB_MEMORY)?"memory":"document")))return 0;
    const char *wire=json_object_to_json_string_ext(q,JSON_C_TO_STRING_PLAIN);
    if(!wire)return 0;
    if(cmd->action==CLI_KB_GRAPH||cmd->action==CLI_KB_NEIGHBORS)return cli_kb_graph_read(h,q,out);
    if(cmd->action==CLI_KB_SETTINGS){
        const char *directory=cli_kb_string(field(h->identity,"directory"));
        data=cli_kb_checked(h,desktop_response(dc_read_identity_domain(directory,h->target->expected,wire,
            cli_kb_settings_reader)));
    }else if(cmd->flags&CLI_KB_VIEW)data=cli_kb_view(h,wire,cmd->action==CLI_KB_COLLECTIONS);
    else if(cmd->action==CLI_KB_TICK){
        if(cli_kb_tick(h,out))data=cli_kb_call(h,0,"{\"op\":\"knowledge.index.status\"}");
    }else if(cmd->flags&CLI_KB_LOOPBACK){
        int bearer=cmd->flags&CLI_KB_BEARER;
        data=cli_kb_checked(h,desktop_response(dc_local_index_query(&cli_kb_callbacks,h,wire,
            bearer?cli_kb_credential:NULL)));
        /* 通用查询允许词法回退，显式受保护命令必须证明本次向量检索成功。 */
        if(bearer&&data&&(!h->token||!text_is(field(data,"semantic"),"used"))){
            json_object_put(data);
            return cli_kb_fail(h,1,CLI_ORIGINAL_notice_protected_embedding_unavailable_c_026e1bf3);
        }
    }else data=cli_kb_call(h,cmd->flags&CLI_KB_VECTOR,wire);
    int ok=data&&cli_kb_project(h,cmd,q,data,out);
    json_object_put(data);
    return ok;
}
static Json *cli_knowledge_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                  int64_t revision,int from_stdin,int *code,const char **error){
    *code=64;*error=CLI_ORIGINAL_notice_invalid_knowledge_command_argumen_42920df7;
    if(!target->expected||strncmp(cmd,"knowledge-",10))return NULL;
    const cli_kb_command *entry=cli_kb_commands;
    while(entry->name&&strcmp(entry->name,cmd+10))entry++;
    if(!entry->name)return NULL;
    cli_kb_command command=*entry;
#ifdef __APPLE__
    if(command.action==CLI_KB_EDIT&&from_stdin)command.flags|=CLI_KB_STDIN;
#endif
    if(command.action==CLI_KB_POLICY)command.flags|=count==1?CLI_KB_VIEW:CLI_KB_TERMINAL;
    if((command.action==CLI_KB_SOURCE&&count==4)||(command.action==CLI_KB_EVIDENCE&&count==2))
        command.flags|=CLI_KB_TERMINAL;
    Json *request=json_object_new_object(),*out=NULL;
    cli_kb_host host={.target=target,.code=64,.error=*error};
    int ok=0;
    if(!request){cli_kb_fail(&host,1,CLI_ORIGINAL_notice_cannot_allocate_knowledge_request_83273285);goto done;}
    if(!cli_kb_arguments(&command,request,count,args,revision,from_stdin))goto done;
    int piped_edit=command.action==CLI_KB_EDIT&&(command.flags&CLI_KB_STDIN);
    if((command.flags&CLI_KB_TERMINAL)&&((!piped_edit&&!isatty(STDIN_FILENO))||!isatty(STDERR_FILENO))){
        cli_kb_fail(&host,64,CLI_ORIGINAL_notice_this_knowledge_action_requires_4a64ebc3);goto done;
    }
    host.identity=cli_desktop_identity(target);
    if(!host.identity){cli_kb_fail(&host,69,CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1);goto done;}
    cli_kb_fail(&host,1,CLI_ORIGINAL_notice_knowledge_result_unavailable_chec_b99f90e1);
    if(from_stdin||!(command.flags&CLI_KB_VIEW)||(command.flags&CLI_KB_TERMINAL)){
        /* 读正文、打开写者之前就拒绝未绑定或绑定错人的仓库。 */
        Json *status=cli_kb_view(&host,"{\"op\":\"knowledge.index.status\"}",0);
        if(!status)goto done;
        json_object_put(status);
    }
    if(from_stdin){
        size_t maximum=command.action==CLI_KB_IMPORT?262144:4096;
        char *text=desktop_input(maximum);
        if(!text){cli_kb_fail(&host,64,CLI_ORIGINAL_notice_expected_nonblank_bounded_non_ed871df9);goto done;}
        int added=add_text(request,command.action==CLI_KB_SEARCH?"query":"text",text);
        free(text);
        if(!added||!cli_kb_current(&host))goto done;
    }
    if((command.flags&CLI_KB_TERMINAL)&&!cli_kb_prepare(&host,&command,request))goto done;
    out=json_object_new_object();
    ok=add_text(out,"identity",target->expected)&&cli_kb_execute(&host,&command,request,out)&&cli_kb_current(&host);
done:
    if(host.token){
        volatile char *bytes=host.token;
        for(size_t i=0,n=strlen(host.token);i<n;i++)bytes[i]=0;
        dc_free(host.token);
    }
    cli_kb_release(&host);
    json_object_put(host.identity);json_object_put(request);
    if(!ok){json_object_put(out);*code=host.code;*error=host.error;return NULL;}
    *code=0;*error=NULL;return out;
}
