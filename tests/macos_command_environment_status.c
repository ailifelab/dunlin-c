/* Canonical desktop adapter with injected resolver/private-probe callees.
 * No App/helper launch, guest, network, credentials or filesystem mutation.
 * Positive signature and snapshot behavior remain separate native acceptance. */
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct json_object *fault_object(void);
static struct json_object *fault_boolean(json_bool);
static struct json_object *fault_string(const char *);
static int fault_add(struct json_object *,const char *,struct json_object *);
#define json_object_new_object fault_object
#define json_object_new_boolean fault_boolean
#define json_object_new_string fault_string
#define json_object_object_add fault_add
#define workspace_local_bundle_resolve test_resolve
#define workspace_local_bundle_resolve_with_reason test_resolve_reason
#define workspace_local_host_store_open test_open
#define workspace_guest_host_store_close test_close
#define workspace_local_host_probe test_probe
#include "../desktop/workspace_guest.c"
#undef json_object_new_object
#undef json_object_new_boolean
#undef json_object_new_string
#undef json_object_object_add
#undef workspace_local_bundle_resolve
#undef workspace_local_bundle_resolve_with_reason
#undef workspace_local_host_store_open
#undef workspace_guest_host_store_close
#undef workspace_local_host_probe

static int available=1,open_ok=1,opened,closed,probed,resolved,alloc_at,alloc_count;
static ah_status probe_status=AH_DONE;
static const char *probe_text="private snapshot result";
static const char *expected_argv[]={"/fixture/node","--check","input.js",NULL};
static const char unavailable[]="可通过 设置 → 命令执行环境 启用本机执行器";
static int fail_allocation(void){return ++alloc_count==alloc_at;}
static struct json_object *fault_object(void){return fail_allocation()?NULL:json_object_new_object();}
static struct json_object *fault_boolean(json_bool b){return fail_allocation()?NULL:json_object_new_boolean(b);}
static struct json_object *fault_string(const char *s){return fail_allocation()?NULL:json_object_new_string(s);}
static int fault_add(struct json_object *o,const char *k,struct json_object *v){
 return fail_allocation()?-1:json_object_object_add(o,k,v);
}
int test_resolve(workspace_local_bundle *paths){(void)paths;resolved++;return available;}
int test_resolve_reason(workspace_local_bundle *paths,const char **reason){
 (void)paths;resolved++;if(reason)*reason=available?NULL:"helper_unavailable";return available;
}
int test_open(workspace_guest_host_store *s,const char *state){
 (void)s;if(strcmp(state,"/fixture/private-state"))return 0;opened++;return open_ok;
}
void test_close(workspace_guest_host_store *s){(void)s;closed++;}
ah_status test_probe(const workspace_guest_host_store *s,int workspace,const char *const argv[],
 const char *input,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out){
 (void)s;(void)hooks;
 if(workspace!=7||argv!=expected_argv||strcmp(input,"input.js")||cap!=4096||timeout!=1000)return AH_FAILED;
 probed++;*out=strdup(probe_text);return probe_status;
}
static void reset(void){opened=closed=probed=resolved=0;}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);return 1;}}while(0)
static struct json_object *field(struct json_object *o,const char *name){
 struct json_object *v=NULL;json_object_object_get_ex(o,name,&v);return v;
}

int main(void){
 struct dc_workspace_guest guest={0};
 dc_workspace_guest_route route={.guest=&guest,.local_state="/fixture/private-state"};
 char *out=NULL;reset();
 ah_status status=dc_workspace_local_probe(&route,7,expected_argv,"input.js",NULL,4096,1000,&out);
 int guest_probe_ok=status==AH_DONE&&opened==1&&probed==1&&closed==1&&out&&!strcmp(out,probe_text);
 free(out);out=NULL;CHECK(guest_probe_ok);
 puts("PASS configured guest does not suppress the separately injected host private snapshot probe");
#ifndef G5_BEFORE
 available=0;reset();status=dc_workspace_local_probe(&route,7,expected_argv,"input.js",NULL,4096,1000,&out);
 CHECK(status==AH_TOOL_UNAVAILABLE&&out&&!strcmp(out,unavailable)&&!opened&&!probed&&!closed);free(out);out=NULL;
 route.local_state=NULL;reset();status=dc_workspace_local_probe(&route,7,expected_argv,"input.js",NULL,4096,1000,&out);
 CHECK(status==AH_TOOL_UNAVAILABLE&&out&&!strcmp(out,unavailable)&&!opened&&!probed);free(out);out=NULL;
 route.local_state="/fixture/private-state";available=1;
 probe_status=AH_TOOL_UNAVAILABLE;probe_text=unavailable;
 reset();status=dc_workspace_local_probe(&route,7,expected_argv,"input.js",NULL,4096,1000,&out);
 CHECK(status==AH_TOOL_UNAVAILABLE&&out&&!strcmp(out,unavailable)&&opened==1&&closed==1);free(out);out=NULL;
 probe_status=AH_READ_FAILED;probe_text="ordinary snapshot read failure";
 reset();status=dc_workspace_local_probe(&route,7,expected_argv,"input.js",NULL,4096,1000,&out);
 CHECK(status==AH_READ_FAILED&&out&&!strcmp(out,probe_text));free(out);out=NULL;
 probe_status=AH_UNKNOWN;probe_text="unknown result retained";
 status=dc_workspace_local_probe(&route,7,expected_argv,"input.js",NULL,4096,1000,&out);
 CHECK(status==AH_UNKNOWN&&out&&!strcmp(out,probe_text));free(out);out=NULL;
 probe_status=AH_CANCELLED;
 status=dc_workspace_local_probe(&route,7,expected_argv,"input.js",NULL,4096,1000,&out);
 CHECK(status==AH_CANCELLED);free(out);out=NULL;
 open_ok=0;reset();status=dc_workspace_local_probe(&route,7,expected_argv,"input.js",NULL,4096,1000,&out);
 CHECK(status==AH_READ_FAILED&&opened==1&&!probed&&!closed);free(out);out=NULL;open_ok=1;
 puts("PASS missing/late unauthenticated helper is unavailable before launch; storage/read/cancel/unknown retain distinct outcomes");

 dc_store store;memset(&store,0,sizeof store);
 CHECK(dc_workspace_command_environment_status(NULL)==NULL);
 for(int has_guest=0;has_guest<2;has_guest++)for(int local=0;local<2;local++){
  store.workspace_guest=has_guest?&guest:NULL;available=local;dc_store before=store;reset();
  struct json_object *result=dc_workspace_command_environment_status(&store);CHECK(result);
  const char *backend=has_guest?"guest":local?"local":"unavailable";
  CHECK(!strcmp(json_object_get_string(field(result,"backend")),backend));
  CHECK(json_object_get_boolean(field(field(result,"local"),"available"))==local);
  CHECK(json_object_get_boolean(field(field(result,"guest"),"configured"))==has_guest);
  CHECK(local?field(field(result,"local"),"reason")==NULL:
   !strcmp(json_object_get_string(field(field(result,"local"),"reason")),"helper_unavailable"));
  CHECK(!memcmp(&before,&store,sizeof store)&&resolved==1&&!opened&&!probed&&!closed);
  json_object_put(result);
  alloc_count=0;result=dc_workspace_command_environment_status(&store);CHECK(result);int allocations=alloc_count;json_object_put(result);
  for(int i=1;i<=allocations;i++){
   alloc_at=i;alloc_count=0;reset();result=dc_workspace_command_environment_status(&store);
   CHECK(result==NULL&&!memcmp(&before,&store,sizeof store)&&!opened&&!probed&&!closed);
  }
  alloc_at=0;
 }
 puts("PASS status uses authenticated resolver for all guest/local combinations; no open/probe/store mutation; JSON allocation/transfer faults fail closed");
#endif
 return 0;
}
