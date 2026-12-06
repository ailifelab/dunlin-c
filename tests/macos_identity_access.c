/* Real private SQLite stores and the Desktop C host. No model, vault or UI
 * fixtures: this check cannot establish native UI/provider acceptance. */
#include <dunlin/desktop.h>
#include <dunlin/knowledge.h>
#include <json-c/json.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static struct json_object *take(char *raw){
 assert(raw);struct json_object *v=json_tokener_parse(raw);dc_free(raw);assert(v);return v;
}
static struct json_object *field(struct json_object *v,const char *key){
 struct json_object *out=NULL;json_object_object_get_ex(v,key,&out);return out;
}
static void ok(char *raw){
 struct json_object *v=take(raw);
 if(!json_object_get_boolean(field(v,"ok")))fprintf(stderr,"%s\n",json_object_to_json_string(v));
 assert(json_object_get_boolean(field(v,"ok")));json_object_put(v);
}
static void denied(char *raw,const char *code){
 struct json_object *v=take(raw);
 assert(!json_object_get_boolean(field(v,"ok")));
 assert(!strcmp(json_object_get_string(field(v,"error")),code));
 assert(!field(v,"data"));json_object_put(v);
}
int main(int argc,char **argv){
 assert(argc==2);char a_path[4096],b_path[4096];
 snprintf(a_path,sizeof a_path,"%s/person-a",argv[1]);snprintf(b_path,sizeof b_path,"%s/person-b",argv[1]);
 assert(!mkdir(a_path,0700)&&!mkdir(b_path,0700));
 dc_store *a=dc_open(a_path),*b=dc_open(b_path);assert(a&&b);
 assert(dc_bind_identity(a,"person-a")&&dc_bind_identity(b,"person-b"));
 assert(!dc_bind_identity(b,"person-a"));
 assert(!dc_identity_access_error(a,"person-a"));
 assert(!strcmp(dc_identity_access_error(b,"person-a"),"identity_access_denied"));
 assert(dc_add_chat(a,"same-chat","A chat","")&&dc_add_chat(b,"same-chat","B chat",""));
 ok(dc_chat_draft_request(a,"{\"op\":\"chats.update\",\"id\":\"same-chat\",\"field\":\"draft\",\"value\":\"G2_DRAFT_A\"}"));
 ok(dc_chat_draft_request(b,"{\"op\":\"chats.update\",\"id\":\"same-chat\",\"field\":\"draft\",\"value\":\"G2_DRAFT_B\"}"));
 const char *doc="{\"op\":\"knowledge.add\",\"id\":\"same-doc\",\"scope\":\"global\",\"scopeID\":\"\",\"name\":\"Document\",\"text\":\"REAL_G2_PRIVATE_B\"}";
 ok(dc_identity_knowledge_call(b,"person-b",doc));
 denied(dc_identity_knowledge_call(b,"person-a","{\"op\":\"graph.get\",\"id\":\"same-doc\"}"),"identity_access_denied");
 denied(dc_identity_knowledge_call(b,NULL,"{\"op\":\"knowledge.list\"}"),"identity_not_bound");
 const char *messages="{\"op\":\"chat.messages\",\"chat\":\"same-chat\"}";
 denied(dc_read_identity_view(b_path,"person-a",messages),"identity_access_denied");
 denied(dc_read_identity_view(b_path,NULL,messages),"identity_not_bound");
 ok(dc_read_identity_view(b_path,"person-b",messages));
 struct json_object *v=take(dc_read_identity_view(a_path,"person-a","{\"op\":\"chats.metadata\",\"id\":\"same-chat\"}"));
 assert(strstr(json_object_to_json_string(v),"G2_DRAFT_A")&&!strstr(json_object_to_json_string(v),"G2_DRAFT_B"));json_object_put(v);
 const char *config="{\"op\":\"config.save\",\"revision\":0,\"models\":[{\"id\":\"model-b\",\"name\":\"B model\",\"endpoint\":\"https://example.invalid/v1\",\"model\":\"owned\",\"protocolName\":\"chat\",\"maxOutput\":1024,\"providerID\":\"provider-b\",\"authentication\":\"bearer\",\"credentialID\":\"credential-b\",\"credentialRevision\":1}],\"providers\":[{\"id\":\"provider-b\",\"name\":\"B\",\"endpoint\":\"https://example.invalid/v1\",\"protocolName\":\"chat\",\"authentication\":\"bearer\",\"credentialID\":\"credential-b\",\"credentialRevision\":1}]}";
 ok(dc_workspace_request(b,config));
 ok(dc_identity_credential_check(b_path,"credential-b"));
 denied(dc_identity_credential_check(a_path,"credential-b"),"identity_credential_denied");
 denied(dc_read_identity_view(b_path,"person-a","{\"op\":\"identity.credential.check\",\"reference\":\"credential-b\"}"),"identity_access_denied");
 denied(dc_identity_credential_check(b_path,"foreign-or-unknown"),"identity_credential_denied");
 /* Actual existing preview/delete path, scoped to A only. */
 ok(dc_workspace_request(a,"{\"op\":\"chats.cleanup.preview\",\"id\":\"same-chat\"}"));
 assert(dc_delete_chat(a,"same-chat"));
 ok(dc_read_identity_view(b_path,"person-b",messages));
 v=take(dc_read_identity_view(b_path,"person-b","{\"op\":\"chats.metadata\",\"id\":\"same-chat\"}"));
 assert(strstr(json_object_to_json_string(v),"G2_DRAFT_B"));json_object_put(v);
 ok(dc_identity_knowledge_call(b,"person-b","{\"op\":\"graph.get\",\"id\":\"same-doc\"}"));
 ok(dc_identity_credential_check(b_path,"credential-b"));
 dc_close(a);dc_close(b);
 puts("PASS real C/SQLite: immutable owner, explicit cross-identity chat/knowledge/credential rejection; identical chat IDs preserve separate drafts; A preview/delete leaves B chat/draft/knowledge/credential reference intact. No provider, Keychain secret or native UI claim.");
 return 0;
}
