#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#include "target_envelope.h"
#include "dunlin/compact/runtime.h"
#include "dunlin/compact/request_prompt.h"
#include "dunlin/content_hash.h"
#include "../dunlin-compact/runtime/intent.h"
#include <json-c/json.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct json_object J;
typedef struct {
    const dc_envelope_options *options;
    dc_target_envelope *output;
    dc_envelope_status failure;
    int intentional_abort;
} capture;
static J *get(J *o,const char *name) { J *v=NULL; if(o) json_object_object_get_ex(o,name,&v); return v; }
static const char *text(J *o,const char *name) {
    J *v=get(o,name); return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
}
static const char *wire(J *o) { return json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN); }
static int put(J *o,const char *key,J *v) {
    if(!v) return 0;
    if(json_object_object_add(o,key,v)) {json_object_put(v);return 0;}
    return 1;
}
static int push(J *o,J *v) {
    if(!v) return 0;
    if(json_object_array_add(o,v)) {json_object_put(v);return 0;}
    return 1;
}
/* 限制预序列化工作量，最终协议正文还要独立核对实际长度。 */
static int charge(size_t *left,size_t n) {
    if(n>*left) return 0;
    *left-=n;return 1;
}
static int bounded_text(const char *s,size_t n,size_t *left) {
#ifdef __APPLE__
    /* 普通 UTF-8 字节不需要六倍转义。逐字节计入引号、斜杠和控制字符的
     * 保守上界，避免正常的长历史在压缩前被拒绝。 */
    if(!s||*left<2||n>*left-2||strlen(s)!=n||!ah_utf8_text(s,n))return 0;
    size_t available=*left-2;
    for(size_t i=0;i<n;i++){
        unsigned char c=(unsigned char)s[i];
        size_t cost=c<32?6:(c=='"'||c=='/'||c=='\\')?2:1;
        if(!charge(&available,cost))return 0;
    }
    *left=available;
    return 1;
#else
    return s && strlen(s)==n && ah_utf8_text(s,n) && *left>=2 &&
        n<=(*left-2)/6 && charge(left,n*6+2);
#endif
}
static int bounded_tree(J *o,size_t *left,unsigned depth) {
    if(depth>64 || !charge(left,2)) return 0;
    switch(json_object_get_type(o)) {
    case json_type_string:
        return bounded_text(json_object_get_string(o),(size_t)json_object_get_string_len(o),left);
    case json_type_object: {
        json_object_object_foreach(o,key,value) {
            if(!bounded_text(key,strlen(key),left) || !bounded_tree(value,left,depth+1)) return 0;
        }
        return 1;
    }
    case json_type_array:
        for(size_t i=0;i<json_object_array_length(o);i++)
            if(!bounded_tree(json_object_array_get_idx(o,i),left,depth+1)) return 0;
        return 1;
    case json_type_double:
        return isfinite(json_object_get_double(o)) && charge(left,64);
    case json_type_int: return charge(left,24);
    case json_type_boolean: return charge(left,5);
    case json_type_null: return charge(left,4);
    }
    return 0;
}
static int stopped(const dc_envelope_options *o) { return o->cancelled && o->cancelled(o->cancel_user); }
#ifdef DC_TARGET_ENVELOPE_FAULTS
extern char *dc_test_envelope_copy(const char *);
static char *copy(const char *s) { return dc_test_envelope_copy(s); }
#else
static char *copy(const char *s) { return s ? strdup(s) : NULL; }
#endif
void dc_target_envelope_release(dc_target_envelope *out) {
    if (!out) return;
    free(out->body); free(out->url); free(out->metadata);
    *out=(dc_target_envelope){.status=DC_ENVELOPE_INVALID,.model_status=DUNLIN_MODEL_INVALID};
}
static dc_envelope_status fail(dc_target_envelope *out,dc_envelope_status status) {
    unsigned captures=out->captures,version=out->transport_version;
    dunlin_model_status model=out->model_status;
    dc_target_envelope_release(out); out->status=status;
    out->captures=captures; out->transport_version=version; out->model_status=model; return status;
}
static int public_fields(J *profile) {
    static const char *const allowed[]={"base_url","model","protocol","max_tokens","temperature",
#ifdef __APPLE__
        /* 传输前仍逐字核对整个请求，工具面的合法值由运行时配置解析器校验。 */
        "tool_surface",
#endif
        "enable_thinking","omlx_chat_template","reasoning_effort","reasoning_capabilities",
        "chat_tool_metadata","stream","timeout_ms","system_prompt","max_messages",
        "max_context_bytes","max_message_bytes","max_response_bytes",NULL};
    if (!json_object_is_type(profile,json_type_object)) return 0;
    json_object_object_foreach(profile,key,value) {
        (void)value; unsigned i=0; while(allowed[i] && strcmp(allowed[i],key)) ++i;
        if (!allowed[i]) return 0;
    }
    return text(profile,"base_url") && text(profile,"model");
}
static int text_history(J *history) {
    if (!json_object_is_type(history,json_type_array) || !json_object_array_length(history)) return 0;
    const char *last_user=NULL;
    for(size_t i=0;i<json_object_array_length(history);++i) {
        J *m=json_object_array_get_idx(history,i);
        if (!json_object_is_type(m,json_type_object)) return 0;
        json_object_object_foreach(m,key,value) {
            (void)value;
            if(strcmp(key,"role") && strcmp(key,"content") && strcmp(key,"tool_calls") &&
                strcmp(key,"tool_call_id") && strcmp(key,"name")) return 0;
        }
        const char *role=text(m,"role");
        if(!role || (strcmp(role,"system") && strcmp(role,"user") && strcmp(role,"assistant") && strcmp(role,"tool"))) return 0;
        J *content=get(m,"content");
        if(content && !json_object_is_type(content,json_type_string) && !json_object_is_type(content,json_type_null)) return 0;
        if(!strcmp(role,"user")) last_user=text(m,"content");
    }
    /* The production installation resolver can replace a colloquial followup.
     * Conservatively refuse its candidate marker rather than let an allocation
     * failure in an optional probe masquerade as proof of no transformation. */
    return !(last_user && strstr(last_user,"那")) && !dunlin_install_needs_verification(history);
}
static char *source_identity(J *profile,J *history,J *schemas,char digest[65]) {
    J *a=json_object_new_array(); if(!a) return NULL;
    J *values[]={profile,history,schemas};
    for(unsigned i=0;i<sizeof values/sizeof *values;i++) {
        J *owned=values[i]?json_object_get(values[i]):NULL;
        /* Failed add does not consume owned. NULL remains a real JSON null
         * slot, including the absent-schema shape of the original identity. */
        if(json_object_array_add(a,owned)) {json_object_put(owned);json_object_put(a);return NULL;}
    }
    const char *s=wire(a); char *result=copy(s);
    if(result) dc_sha256(result,strlen(result),digest);
    json_object_put(a); return result;
}
static int final_endpoint_valid(const dunlin_http_request *req,int native) {
    const char *query=strchr(req->url,'?');
    if(!query) return dunlin_model_url_valid(req->url);
    /* Validate the actual transport endpoint, not an API root. The one public
     * query emitted by our Gemini streaming serializer is allowed exactly;
     * auth/arbitrary queries, fragments and other protocol paths remain denied.
     * The shared root validator is deliberately unchanged. */
    static const char suffix[] = ":streamGenerateContent";
    size_t n=(size_t)(query-req->url),tail=sizeof suffix-1;
    char root[2049];
    if(!native || !req->stream || strcmp(query,"?alt=sse") || n>=sizeof root || n<tail ||
        memcmp(req->url+n-tail,suffix,tail)) return 0;
    memcpy(root,req->url,n);root[n]=0;
    return strstr(root,"/models/") && dunlin_model_url_valid(root);
}
static dunlin_http_result collect(capture *c,const dunlin_http_request *req,
    const dunlin_http_request_v2 *v2,long *status) {
    *status=0; ++c->output->captures;
    c->output->transport_version=v2?2:1;
    if(stopped(c->options)) { c->failure=DC_ENVELOPE_CANCELLED; return DUNLIN_HTTP_ABORTED; }
    if(c->output->captures!=1 || !req || !req->url || !req->json || req->bearer ||
        !final_endpoint_valid(req,v2!=NULL)) { c->failure=DC_ENVELOPE_INVALID; return DUNLIN_HTTP_ABORTED; }
    size_t n=strnlen(req->json,c->options->max_body_bytes+1);
    if(n>c->options->max_body_bytes) { c->failure=DC_ENVELOPE_LIMIT; return DUNLIN_HTTP_ABORTED; }
    J *metadata=json_object_new_object(),*headers=json_object_new_array(),*identity=json_object_new_array();
    if(!metadata || !headers || !identity) { json_object_put(metadata);json_object_put(headers);json_object_put(identity); c->failure=DC_ENVELOPE_FAILED;return DUNLIN_HTTP_ABORTED; }
    if(!put(metadata,"headers",headers)) {json_object_put(metadata);json_object_put(identity);c->failure=DC_ENVELOPE_FAILED;return DUNLIN_HTTP_ABORTED;}
    if(v2) {
        if(v2->header_count>16 || (v2->header_count && !v2->headers)) goto invalid;
        for(size_t i=0;i<v2->header_count;i++) {
            const dunlin_http_header *h=&v2->headers[i];
            /* Check the name before accessing its value; auth data is never
             * inspected or retained, even on a violated caller invariant. */
            if(!h->name || (strcmp(h->name,"anthropic-version") && strcmp(h->name,"anthropic-beta") && strcmp(h->name,"Content-Type"))) goto invalid;
            if(!h->value || strlen(h->value)>256 || strpbrk(h->value,"\r\n")) goto invalid;
            J *row=json_object_new_array(); if(!row) goto failed;
            if(!push(row,json_object_new_string(h->name)) || !push(row,json_object_new_string(h->value))) {json_object_put(row);goto failed;}
            if(!push(headers,row)) goto failed;
        }
        if(v2->accept && !put(metadata,"accept",json_object_new_string(v2->accept))) goto failed;
    }
    if(!put(metadata,"method",json_object_new_string("POST"))) goto failed;
    c->output->body=copy(req->json); c->output->url=copy(req->url); c->output->metadata=copy(wire(metadata));
    if(!c->output->body || !c->output->url || !c->output->metadata) goto failed;
    if(!push(identity,json_object_new_string(req->url)) ||
       !push(identity,json_object_new_string(req->json)) ||
       !push(identity,json_object_get(metadata))) goto failed;
    dc_sha256(req->json,n,c->output->body_sha256);
    const char *encoded=wire(identity); dc_sha256(encoded,strlen(encoded),c->output->envelope_sha256);
    c->output->body_bytes=n; c->intentional_abort=1;
    json_object_put(metadata);json_object_put(identity);return DUNLIN_HTTP_ABORTED;
invalid:
    c->failure=DC_ENVELOPE_INVALID;json_object_put(metadata);json_object_put(identity);return DUNLIN_HTTP_ABORTED;
failed:
    c->failure=DC_ENVELOPE_FAILED;json_object_put(metadata);json_object_put(identity);return DUNLIN_HTTP_ABORTED;
}
static dunlin_http_result collect1(void *user,const dunlin_http_request *req,long *status) {
    return collect(user,req,NULL,status);
}
static dunlin_http_result collect2(void *user,const dunlin_http_request_v2 *req,long *status) {
    return collect(user,req?&req->request:NULL,req,status);
}
static int fits(dunlin_runtime *runtime,J *profile,J *history,J *schemas) {
    J *request=NULL,*system=NULL,*followup=NULL;
    char error[128]; const ah_limits *l=dunlin_limits(runtime);
    if(dunlin_request_prompt(text(profile,"system_prompt"),NULL,NULL,history,schemas,
        &request,&system,&followup,error,sizeof error)!=DUNLIN_MODEL_OK) return 0;
    size_t bytes=strlen(wire(request)),tool_bytes=schemas?strlen(wire(schemas)):0;
    int ok=json_object_array_length(request)<=l->max_messages && bytes<l->max_context_bytes &&
        tool_bytes<l->max_context_bytes-bytes;
    for(size_t i=0;ok && i<json_object_array_length(request);i++)
        ok=strlen(wire(json_object_array_get_idx(request,i)))<=l->max_message_bytes;
    json_object_put(request);return ok;
}
dc_envelope_status dc_target_envelope_collect(const dc_envelope_options *o,J *profile,J *history,
    J *schemas,dc_target_envelope *out) {
    if(!out) return DC_ENVELOPE_INVALID;
    *out=(dc_target_envelope){.status=DC_ENVELOPE_INVALID,.model_status=DUNLIN_MODEL_INVALID};
    if(!o || o->version!=DC_TARGET_ENVELOPE_VERSION || !o->scratch_parent || !o->max_body_bytes ||
        o->max_body_bytes>=INT_MAX || !public_fields(profile) ||
        (schemas && !json_object_is_type(schemas,json_type_array))) return out->status;
    if(o->required_tool || o->unavailable_components || o->lower_bound_only || !text_history(history))
        return fail(out,DC_ENVELOPE_UNSUPPORTED);
    if(stopped(o)) return fail(out,DC_ENVELOPE_CANCELLED);
    size_t input_left=o->max_body_bytes;
    if(!bounded_tree(profile,&input_left,0) || !bounded_tree(history,&input_left,0) ||
        (schemas && !bounded_tree(schemas,&input_left,0))) return fail(out,DC_ENVELOPE_LIMIT);
    struct stat st; char parent[PATH_MAX],dir[PATH_MAX],config_path[PATH_MAX],work[PATH_MAX],session[PATH_MAX];
    if(lstat(o->scratch_parent,&st) || !S_ISDIR(st.st_mode) || st.st_uid!=geteuid() ||
        (st.st_mode&0777)!=0700 || !realpath(o->scratch_parent,parent) || strlen(parent)>PATH_MAX-64 ||
        snprintf(dir,sizeof dir,"%s/envelope.XXXXXX",parent)>=(int)sizeof dir) return out->status;
    char source_digest[65]; char *source=source_identity(profile,history,schemas,source_digest);
    if(!source) return fail(out,DC_ENVELOPE_FAILED);
    if(!mkdtemp(dir)) { free(source);return fail(out,DC_ENVELOPE_FAILED); }
    snprintf(config_path,sizeof config_path,"%s/config.json",dir);
    snprintf(work,sizeof work,"%s/work",dir);snprintf(session,sizeof session,"%s/sessions",dir);
    dc_envelope_status result=DC_ENVELOPE_FAILED; dunlin_runtime *runtime=NULL;
    J *cfg=NULL,*answer=NULL; int fd=-1,config_created=0,work_created=0;
    capture c={o,out,DC_ENVELOPE_PREPARED,0};
    dunlin_http_v1 v1={collect1,&c}; dunlin_http_v2 v2={collect2,&c};
    if(json_object_deep_copy(profile,&cfg,NULL) || !cfg) goto done;
    J *plugins=json_object_new_array(),*enabled=json_object_new_array();
    if(!plugins || !enabled) {json_object_put(plugins);json_object_put(enabled);goto done;}
    if(!push(plugins,json_object_new_string("model"))) {json_object_put(plugins);json_object_put(enabled);goto done;}
    if(!put(cfg,"plugins",plugins)) {json_object_put(enabled);goto done;}
    if(!put(cfg,"enabled_tools",enabled) || !put(cfg,"workspace",json_object_new_string(work)) ||
        !put(cfg,"session_dir",json_object_new_string(session))) goto done;
    const char *raw=wire(cfg);size_t length=strlen(raw);
    if(length>=16384) { result=DC_ENVELOPE_LIMIT;goto done; }
    if(mkdir(work,0700)) goto done;
    work_created=1;fd=open(config_path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if(fd<0) goto done;
    config_created=1;
    size_t written=0;
    while(written<length) { ssize_t n=write(fd,raw+written,length-written);if(n<0 && errno==EINTR) continue;if(n<=0) goto done;written+=(size_t)n; }
    if(close(fd)) { fd=-1;goto done; } fd=-1;
    char error[256];runtime=dunlin_open_with_transports(config_path,NULL,&v1,&v2,error,sizeof error);
    if(!runtime) {result=DC_ENVELOPE_INVALID;goto done;}
    const char *absent[]={"tools","sessions","loop","permission","clock"};
    for(unsigned i=0;i<sizeof absent/sizeof *absent;i++) if(ak_get(dunlin_scope(runtime),absent[i],1)) goto done;
    const dunlin_model_v1 *model=ak_get(dunlin_scope(runtime),"model",1);
    if(!model || model->config.key_env) goto done;
    if(!fits(runtime,profile,history,schemas)) {result=DC_ENVELOPE_NEEDS_PROJECTION;goto done;}
    dunlin_model_events events={.user=o->cancel_user,.cancelled=o->cancelled};
    out->model_status=model->complete(&model->config,history,schemas,&events,&answer,error,sizeof error);
    if(stopped(o)) {result=DC_ENVELOPE_CANCELLED;goto done;}
    if(c.failure!=DC_ENVELOPE_PREPARED) {result=c.failure;goto done;}
    if(out->captures!=1 || !c.intentional_abort || !out->body || answer || out->model_status!=DUNLIN_MODEL_CANCELLED) goto done;
    char after_digest[65];char *after=source_identity(profile,history,schemas,after_digest);
    int unchanged=after && !strcmp(source,after); free(after);
    if(!unchanged) goto done;
    memcpy(out->source_sha256,source_digest,65);
    out->covered=DC_TM_TEXT|DC_TM_TEMPLATE|(schemas && json_object_array_length(schemas)?DC_TM_SCHEMA:0);
    result=DC_ENVELOPE_PREPARED;
done:
    if(runtime && dunlin_close(runtime)!=AK_OK) result=DC_ENVELOPE_CLEANUP_FAILED;
    if(fd>=0 && close(fd)) result=DC_ENVELOPE_CLEANUP_FAILED;
    if(config_created && unlink(config_path)) result=DC_ENVELOPE_CLEANUP_FAILED;
    if(work_created && rmdir(work)) result=DC_ENVELOPE_CLEANUP_FAILED;
    if(!lstat(session,&st) || errno!=ENOENT) result=DC_ENVELOPE_CLEANUP_FAILED;
    if(rmdir(dir)) result=DC_ENVELOPE_CLEANUP_FAILED;
    free(source);json_object_put(cfg);json_object_put(answer);
    if(result!=DC_ENVELOPE_PREPARED) return fail(out,result);
    out->status=result;return result;
}
