/* 共享手工命令的公开范围与参数约束。这里只处理调用方传入的活动贡献和工具表，
 * 不启动宿主、不取凭据。索引拥有命令声明的引用，调用方释放。 */
#include "../modules/json_fields.h"
#include "dunlin/agent_schema.h"
#include "dunlin/compact/json.h"
#include <strings.h>

typedef struct json_object PublicJSON;
typedef struct {
    const char *source,*package,*version,*digest,*owner,*config;
} dc_public_owner;

static int public_text_is(PublicJSON *value,const char *expected){
    return eq(json_text(value,SIZE_MAX),expected);
}
static int public_add_text(PublicJSON *out,const char *key,const char *value){
    return value&&put(out,key,json_object_new_string(value));
}
/* 共享安装库还支持带作用域的 npm 名称和 local: 摘要，不使用聊天 ID 的字符集。 */
static int dc_public_id(const char *s){
    return s&&*s&&strlen(s)<=256&&
        !s[strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_:./@+")];
}
static const char *dc_public_text(PublicJSON *v){
    if(!json_object_is_type(v,json_type_string))return NULL;
    const char *s=json_object_get_string(v);
    return s&&public_text_is(v,s)?s:NULL;
}
static int dc_public_bool(PublicJSON *row,const char *key,int expected){
    PublicJSON *v=get(row,key);
    return json_object_is_type(v,json_type_boolean)&&json_object_get_boolean(v)==expected;
}
static int dc_public_add_bool(PublicJSON *out,const char *key,int value){
    return put(out,key,json_object_new_boolean(value));
}
static int dc_public_array(PublicJSON *v){
    return json_object_is_type(v,json_type_array);
}
static int dc_public_slot(PublicJSON *client,const char *name){
    PublicJSON *items=get(client,"slots");
    if(dc_public_array(items))for(size_t i=0;i<json_object_array_length(items);i++)
        if(public_text_is(json_object_array_get_idx(items,i),name))return 1;
    return 0;
}
static int dc_public_append(PublicJSON *list,PublicJSON *owned){
    if(!owned||!list||json_object_array_add(list,owned)){
        json_object_put(owned);
        return 0;
    }
    return 1;
}
static PublicJSON *dc_public_find(PublicJSON *list,const char *key,const char *value,const char *key2,const char *value2){
    if(!dc_public_array(list)||!value||(key2&&!value2))return NULL;
    PublicJSON *result=NULL;
    for(size_t i=0;i<json_object_array_length(list);i++){
        PublicJSON *item=json_object_array_get_idx(list,i);
        if(public_text_is(get(item,key),value)&&(!key2||public_text_is(get(item,key2),value2))){
            if(result)return NULL;
            result=item;
        }
    }
    return result;
}
/* 桌面 worker 先分派内置桥接操作，再找插件注册的处理器。即使包把桥接名称
 * 声明成按钮也不能调用它，外部输入也不能自带运行实例前缀。 */
static int dc_public_name(const char *name){
    static const char *const reserved[]={"http","rpc","ui","ws","route","native","storage",
        "config","download","theme.presentation","reasoning.service","compress_context",NULL};
    if(!dc_public_id(name)||strlen(name)>128)return 0;
    if(!strncmp(name,"slash:",6))name+=6;
    else if(!strncmp(name,"tool:",5))name+=5;
    else for(size_t i=0;reserved[i];i++){
        size_t n=strlen(reserved[i]);
        if(!strncmp(name,reserved[i],n)&&(!name[n]||name[n]=='.'))return 0;
    }
    return *name&&*name!='-'&&*name!='.'&&!strpbrk(name,":/");
}
/* 这里接收普通设置对象，凭据与操作描述不能作为配置转交。检查嵌套对象和数组，
 * 兼容常见大小写和分隔符，不尝试从任意自由文本猜测凭据内容。 */
static int dc_public_sensitive_text(const char *s){
    if(!s||strstr(s,"-----BEGIN "))return 1;
    for(const char *p=s;*p;p++){
        if(p==s||strchr(" \t\r\n:=\"'?&",p[-1])){
            static const char *const markers[]={"sk-","api_key=","apikey=","password=","token=",
                "access_token=","client_secret=","cookie:",NULL};
            for(size_t k=0;markers[k];k++)
                if(!strncasecmp(p,markers[k],strlen(markers[k])))return 1;
        }
        if(!strncasecmp(p,"Bearer ",7)||!strncasecmp(p,"Authorization:",14))return 1;
    }
    return 0;
}
static int dc_public_field_allowed(const char *name,int command){
    static const char *const reserved[]={"op","sql","authorization","cookie","password","passwd","token",
        "apikey","accesstoken","refreshtoken","bearertoken","clientsecret","secret","secretkey",
        "privatekey","credential","credentials","credentialid","credentialrevision","keyenvironment",NULL};
    char key[129];
    size_t used=0;
    for(const unsigned char *p=(const unsigned char *)name;*p;p++){
        if(*p=='_'||*p=='-'||*p=='.'||*p==' ')continue;
        if(*p<32||*p==127||used+1==sizeof key)return 0;
        key[used++]=(char)(*p>='A'&&*p<='Z'?*p+'a'-'A':*p);
    }
    if(!used)return 0;
    key[used]=0;
    for(size_t k=0;reserved[k];k++)if(!strcmp(key,reserved[k]))return 0;
    if(command){
        static const char *const controls[]={"proto","constructor","prototype","surface",
            "nativecall","nativecontext","nativequestions","nativetoolapproval","dunlinresources",
            "workspace","workspaceid","cwd","chat","chatid","sessionid","instance","configurationhash",
            "accepthostpermissions","approval","approved","headers","auth","bearer","key",NULL};
        for(size_t k=0;controls[k];k++)if(!strcmp(key,controls[k]))return 0;
        if(strstr(key,"password")||strstr(key,"secret")||strstr(key,"token")||
           strstr(key,"apikey")||strstr(key,"credential"))return 0;
    }
    return 1;
}
static int dc_public_check(PublicJSON *value,int command,int encoded){
    if(dc_public_array(value)){
        for(size_t i=0;i<json_object_array_length(value);i++)
            if(!dc_public_check(json_object_array_get_idx(value,i),command,encoded))return 0;
    }else if(json_object_is_type(value,json_type_object)){
        struct json_object_iter it;
        json_object_object_foreachC(value,it){
            if(!dc_public_field_allowed(it.key,command)||!dc_public_check(it.val,command,encoded))return 0;
        }
    }else if(command&&json_object_is_type(value,json_type_string)){
        const char *raw=dc_public_text(value);
        if(dc_public_sensitive_text(raw))return 0;
        /* 页面常将对象编码成存储字符串。检查嵌套字段，限制重复编码的深度。 */
        raw+=strspn(raw," \t\r\n");
        if(*raw=='{'||*raw=='['||(*raw=='"'&&raw[1])){
            PublicJSON *nested=dunlin_json_parse(raw,strlen(raw));
            if(nested){
                int safe=encoded<3&&dc_public_check(nested,command,encoded+1);
                json_object_put(nested);
                return safe;
            }
            if((*raw=='{'||*raw=='[')&&strchr(raw,'"'))return 0;
        }
    }
    return 1;
}
static int dc_public_nonsecret(PublicJSON *value,int command){
    return dc_public_check(value,command,0);
}
/* 菜单只取当前宿主发布的命令和页面按钮，不从安装包、工具全表或用户输入猜测。
 * 仅有注册处理器而没有公开贡献的命令不可见。 */
static int dc_public_declare(const dc_public_owner *c,PublicJSON *index,PublicJSON *item,const char *owner,PublicJSON *tools){
    const char *name=dc_public_text(get(item,"command"));
    if(name&&!strncmp(name,owner,64)&&name[64]==':')name+=65;
    if(!dc_public_name(name)||dc_public_sensitive_text(name))return 1;
    PublicJSON *schema=NULL,*previous=get(index,name);
    if(previous&&dc_public_bool(index,name,0))return 1;
    if(!previous&&json_object_object_length(index)>=512)return 0;
    if(!strncmp(name,"tool:",5)){
        char full[200];
        snprintf(full,sizeof full,"%s:%s",owner,name);
        PublicJSON *tool=dc_public_find(tools,"plugin",owner,"command",full);
        if(!public_text_is(get(tool,"source"),c->source)||!public_text_is(get(tool,"package"),c->package)||
           !public_text_is(get(tool,"version"),c->version)||!public_text_is(get(tool,"digest"),c->digest)||
           !public_text_is(get(tool,"configurationHash"),c->config)||
           !public_text_is(get(get(tool,"schema"),"name"),name+5))return 1;
        schema=get(get(tool,"schema"),"parameters");
        if(!schema)return 1;
    }else{
        static const char *const keys[]={"inputSchema","parameters","schema",NULL};
        for(size_t i=0;keys[i];i++){
            PublicJSON *declared=NULL;
            if(!json_object_object_get_ex(item,keys[i],&declared))continue;
            if(!declared||schema)goto unsupported;
            schema=declared;
        }
    }
    if(schema){
        if(!dl_agent_schema_valid(schema))goto unsupported;
        PublicJSON *required=get(schema,"required");
        if(required)for(size_t i=0;i<json_object_array_length(required);i++){
            const char *key=dc_public_text(json_object_array_get_idx(required,i));
            if(!key||!dc_public_field_allowed(key,1)||dc_public_sensitive_text(key))goto unsupported;
        }
    }
    /* 同一个命令可同时有按钮和菜单项。冲突或无效声明只禁用该命令，
     * 不能让后来的无参数按钮把它重新开放。 */
    if(previous){
        if(schema?json_object_equal(schema,previous):dc_public_bool(index,name,1))return 1;
        goto unsupported;
    }
    return put(index,name,schema?json_object_get(schema):json_object_new_boolean(1));
unsupported:
    return dc_public_add_bool(index,name,0);
}
static PublicJSON *dc_public_index(const dc_public_owner *c,PublicJSON *items,PublicJSON *tools){
    PublicJSON *index=json_object_new_object();
    int ok=index&&c&&c->owner&&strlen(c->owner)==64&&dc_public_array(items);
    const char *owner=ok?c->owner:NULL;
    for(size_t i=0;ok&&i<json_object_array_length(items);i++){
        PublicJSON *item=json_object_array_get_idx(items,i),*kind=get(item,"kind");
        if(!public_text_is(get(item,"plugin"),owner))continue;
        if(public_text_is(kind,"command"))ok=dc_public_declare(c,index,item,owner,tools);
        else if(public_text_is(kind,"sidebar")||public_text_is(kind,"settings")){
            PublicJSON *actions=get(item,"actions");
            if(dc_public_array(actions))for(size_t j=0;ok&&j<json_object_array_length(actions);j++)
                ok=dc_public_declare(c,index,json_object_array_get_idx(actions,j),owner,tools);
        }
    }
    if(!ok){json_object_put(index);return NULL;}
    return index;
}
/* 不回显标题、描述、示例、默认值和配置。仅展示参数名及其必填性。 */
static int dc_public_describe(PublicJSON *out,PublicJSON *index){
    if(!put(out,"commands",json_object_new_array()))return 0;
    struct json_object_iter it;
    json_object_object_foreachC(index,it){
        if(dc_public_bool(index,it.key,0))continue;
        PublicJSON *row=json_object_new_object(),*properties=get(it.val,"properties"),*required=get(it.val,"required");
        const char *kind=!strncmp(it.key,"slash:",6)?"slash":
            json_object_is_type(it.val,json_type_object)?"schema":"empty";
        if(!dc_public_append(get(out,"commands"),row)||!public_add_text(row,"command",it.key)||
           !public_add_text(row,"arguments",kind))return 0;
        if(!properties)continue;
        if(!put(row,"parameters",json_object_new_array()))return 0;
        struct json_object_iter prop;
        json_object_object_foreachC(properties,prop){
            if(!dc_public_id(prop.key)||!dc_public_field_allowed(prop.key,1)||dc_public_sensitive_text(prop.key))continue;
            int needed=0;
            if(required)for(size_t i=0;i<json_object_array_length(required);i++)
                if(public_text_is(json_object_array_get_idx(required,i),prop.key))needed=1;
            PublicJSON *arg=json_object_new_object();
            if(!dc_public_append(get(row,"parameters"),arg)||!public_add_text(arg,"name",prop.key)||
               !dc_public_add_bool(arg,"required",needed)||
               (get(prop.val,"type")&&!put(arg,"type",json_object_get(get(prop.val,"type")))))return 0;
        }
    }
    return 1;
}
/* 在已校验深度的副本上收紧每层对象，防止通过数组或 oneOf 夹带未声明的参数。
 * 原声明仍要独立匹配，避免收紧某一分支反而让原本歧义的 oneOf 通过。 */
static int dc_public_declared_only(PublicJSON *schema){
    PublicJSON *variants=get(schema,"oneOf"),*type=get(schema,"type");
    if(variants){
        for(size_t i=0;i<json_object_array_length(variants);i++)
            if(!dc_public_declared_only(json_object_array_get_idx(variants,i)))return 0;
        return 1;
    }
    if(!type)return 0;
    if(public_text_is(type,"array"))return dc_public_declared_only(get(schema,"items"));
    if(!public_text_is(type,"object"))return 1;
    PublicJSON *properties=get(schema,"properties");
    if(properties){
        struct json_object_iter it;
        json_object_object_foreachC(properties,it)if(!dc_public_declared_only(it.val))return 0;
    }
    return dc_public_add_bool(schema,"additionalProperties",0);
}
static int dc_public_matches(PublicJSON *schema,const char *name,PublicJSON *args){
    if(!schema)return 0;
    if(json_object_is_type(schema,json_type_boolean))
        return !strncmp(name,"slash:",6)||json_object_object_length(args)==0;
    if(!dl_agent_schema_matches(schema,args))return 0;
    PublicJSON *closed=NULL;
    int ok=!json_object_deep_copy(schema,&closed,NULL)&&dc_public_declared_only(closed)&&
        dl_agent_schema_matches(closed,args);
    json_object_put(closed);
    return ok;
}
