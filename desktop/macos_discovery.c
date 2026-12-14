#ifdef __APPLE__
#include "macos_discovery.h"
#include "macos_host_exec_policy.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/readonly_command.h"
#include "dunlin/content_hash.h"
#include "../dunlin-compact/platform/clock.h"
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pwd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <limits.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
typedef struct json_object J;
typedef struct discovery_session {char key[65];J *cache,*programs;struct discovery_session *next;} discovery_session;
struct dc_discovery_catalog {atomic_uint refs;pthread_mutex_t lock;discovery_session *sessions;};
static J *get(J *o,const char *key){J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex(o,key,&v);return v;}
static const char *str(J *o,const char *key){J *v=get(o,key);if(!json_object_is_type(v,json_type_string))return NULL;const char *s=json_object_get_string(v);return s&&strlen(s)==(size_t)json_object_get_string_len(v)?s:NULL;}
static void text(J *o,const char *key,const char *s){json_object_object_add(o,key,json_object_new_string(s?s:""));}
static J *copy(J *o){J *v=NULL;if(o&&json_object_deep_copy(o,&v,NULL))return NULL;return v;}
static uint64_t now(dc_discovery_run *r){return r->now_ms?r->now_ms(r->clock_user):ah_os_now_ms(NULL);}
static ah_status message(char **out,ah_status status,const char *s){*out=strdup(s);return *out?status:AH_FAILED;}
dc_discovery_catalog *dc_discovery_catalog_open(void){dc_discovery_catalog *c=calloc(1,sizeof *c);if(!c)return NULL;atomic_init(&c->refs,1);if(pthread_mutex_init(&c->lock,NULL)){free(c);return NULL;}return c;}
dc_discovery_catalog *dc_discovery_catalog_retain(dc_discovery_catalog *c){if(c)atomic_fetch_add(&c->refs,1);return c;}
void dc_discovery_catalog_close(dc_discovery_catalog *c){if(!c||atomic_fetch_sub(&c->refs,1)!=1)return;discovery_session *s=c->sessions;while(s){discovery_session *next=s->next;json_object_put(s->cache);json_object_put(s->programs);free(s);s=next;}pthread_mutex_destroy(&c->lock);free(c);}
J *dc_discovery_facts(const char *root,J *registered){
 J *f=json_object_new_object(),*helpers=json_object_new_object(),*paths=json_object_new_array();if(!f||!helpers||!paths){json_object_put(f);json_object_put(helpers);json_object_put(paths);return NULL;}
 text(f,"layer","L0");text(f,"os","macOS");char version[128]="unknown";size_t size=sizeof version;if(sysctlbyname("kern.osproductversion",version,&size,NULL,0))strcpy(version,"unknown");text(f,"osVersion",version);
 struct utsname u;if(!uname(&u))text(f,"arch",u.machine);struct passwd pw,*found=NULL;char buffer[16384];const char *shell="unknown";if(!getpwuid_r(getuid(),&pw,buffer,sizeof buffer,&found)&&found&&pw.pw_shell)shell=pw.pw_shell;text(f,"shell",shell);text(f,"workspace",root);
 CFBundleRef b=CFBundleGetMainBundle();CFURLRef url=b?CFBundleCopyBundleURL(b):NULL;char app[PATH_MAX];
 if(url&&CFURLGetFileSystemRepresentation(url,true,(UInt8*)app,sizeof app)){
  const char *names[]={"Dunlin Project Command.app","dunlin-docker-broker"};char helper[PATH_MAX];
  for(size_t i=0;i<2;i++){int n=snprintf(helper,sizeof helper,"%s/Contents/Helpers/%s",app,names[i]);if(n>0&&n<(int)sizeof helper){struct stat declared;if(!lstat(helper,&declared)&&!S_ISLNK(declared.st_mode))text(helpers,names[i],helper);}}
  snprintf(helper,sizeof helper,"%s/Contents/Helpers/Dunlin Project Command.app",app);
  CFURLRef h=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8*)helper,strlen(helper),true);SecStaticCodeRef code=NULL;CFDictionaryRef info=NULL;
  if(h&&SecStaticCodeCreateWithPath(h,0,&code)==errSecSuccess&&SecCodeCopySigningInformation(code,kSecCSSigningInformation,&info)==errSecSuccess){
   CFDictionaryRef e=CFDictionaryGetValue(info,kSecCodeInfoEntitlementsDict);CFArrayRef a=e?CFDictionaryGetValue(e,CFSTR("com.apple.security.temporary-exception.files.absolute-path.read-only")):NULL;
   if(a&&CFGetTypeID(a)==CFArrayGetTypeID())for(CFIndex i=0;i<CFArrayGetCount(a);i++){CFStringRef v=CFArrayGetValueAtIndex(a,i);char p[PATH_MAX];if(v&&CFGetTypeID(v)==CFStringGetTypeID()&&CFStringGetCString(v,p,sizeof p,kCFStringEncodingUTF8))json_object_array_add(paths,json_object_new_string(p));}
  }if(info)CFRelease(info);if(code)CFRelease(code);if(h)CFRelease(h);
 }if(url)CFRelease(url);
 json_object_object_add(f,"helpers",helpers);json_object_object_add(f,"readonlyExceptions",paths);json_object_object_add(f,"programs",registered?copy(registered):json_object_new_array());json_object_object_add(f,"probeStarts",json_object_new_int(0));return f;
}
static int record(dc_discovery_run *r,const char *layer,const char *query,J *action,J *receipt,int starts){
 sqlite3 *db=r->turn->store->db;
 if(sqlite3_exec(db,"CREATE TABLE IF NOT EXISTS discovery_audit(id INTEGER PRIMARY KEY,chat TEXT NOT NULL,workspace TEXT NOT NULL,layer TEXT NOT NULL,query TEXT NOT NULL,action TEXT NOT NULL,receipt TEXT NOT NULL,probe_starts INTEGER NOT NULL,at INTEGER NOT NULL)",NULL,NULL,NULL)!=SQLITE_OK)return 0;
 sqlite3_stmt *q=NULL;if(sqlite3_prepare_v2(db,"INSERT INTO discovery_audit(chat,workspace,layer,query,action,receipt,probe_starts,at) VALUES(?,?,?,?,?,?,?,?)",-1,&q,NULL)!=SQLITE_OK)return 0;
 J *safe=copy(receipt);if(receipt&&!safe){sqlite3_finalize(q);return 0;}if(!safe)safe=json_object_new_object();if(!safe){sqlite3_finalize(q);return 0;}json_object_object_del(safe,"output");json_object_object_del(safe,"cache");
 const char *a=action?json_object_to_json_string_ext(action,JSON_C_TO_STRING_PLAIN):"{}",*v=json_object_to_json_string_ext(safe,JSON_C_TO_STRING_PLAIN);
 const char *values[]={r->turn->chat,r->root,layer,query?query:"",a,v};int ok=a&&v;
 for(int i=0;i<6&&ok;i++)sqlite3_bind_text(q,i+1,values[i],-1,SQLITE_TRANSIENT);sqlite3_bind_int(q,7,starts);sqlite3_bind_int64(q,8,(sqlite3_int64)time(NULL)*1000);
 ok=ok&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);json_object_put(safe);return ok;
}
static J *observation(const char *state,const char *rule){J *o=json_object_new_object();if(!o)return NULL;text(o,"state",state);text(o,"rule",rule);return o;}
/* A name lookup never launches a process. Do not use the caller's PATH,
 * search the working directory, or admit arbitrary filesystem probes. */
static J *discover_cli(const char *name){
 static const char *dirs[]={"/usr/local/bin/","/opt/homebrew/bin/","/opt/local/bin/","/usr/bin/","/bin/","/usr/sbin/","/sbin/"};
 const char *leaf=strrchr(name,'/');leaf=leaf?leaf+1:name;
 if(!*leaf||*leaf=='.'||strlen(leaf)>255||
    strspn(leaf,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_+.")!=strlen(leaf))
  return observation("denied","use-a-cli-name-or-installed-absolute-path");
 for(size_t i=0;i<sizeof dirs/sizeof dirs[0];i++){
  char path[PATH_MAX];snprintf(path,sizeof path,"%s%s",dirs[i],leaf);
  if(strcmp(name,leaf)&&strcmp(name,path))continue;
  const char *why=NULL;J *pin=dc_host_program_identity(path,&why);
  if(!pin)continue;
  const char *resolved=str(pin,"resolvedProgram");
  const char *base=resolved?strrchr(resolved,'/'):NULL;
  if(!base||!strcmp(base+1,"ssh")||!strcmp(base+1,"scp")||!strcmp(base+1,"sftp")){
   json_object_put(pin);return observation("denied","use-registered-ssh_exec-for-remote-hosts");
  }
  J *o=observation("ok","installed-cli-metadata-only");
  text(o,"program",path);
  json_object_object_add(o,"probeStarts",json_object_new_int(0));
  json_object_object_add(o,"programIdentity",pin);
  return o;
 }
 return observation("unavailable","not-found-or-not-admitted-in-install-directories");
}
static J *query(dc_discovery_run *r,const char *key,const ah_hooks *h,size_t cap,unsigned timeout){
 if(!strncmp(key,"program:",8))return discover_cli(key+8);
 if(!strcmp(key,"os.version")||!strcmp(key,"arch")){J *o=observation("declared","L0-metadata");text(o,"value",str(r->facts,!strcmp(key,"arch")?"arch":"osVersion"));return o;}
 discovery_session *s=r->session;J *cached=get(s->cache,key);uint64_t at=json_object_get_uint64(get(cached,"observed")),clock=now(r);
 if(cached&&clock>=at&&clock-at<600000){J *v=copy(cached);json_object_object_add(v,"cacheHit",json_object_new_boolean(1));json_object_object_add(v,"probeStarts",json_object_new_int(0));return v;}
 const dc_discovery_probe *p=dc_discovery_probe_find(key);if(!p||(r->ordinary&&!p->broker))return observation("unsupported","fixed-probe-not-registered-use-readonly-discovery");
 J *action=json_object_new_object(),*argv=json_object_new_array();if(!action||!argv){json_object_put(action);json_object_put(argv);return NULL;}text(action,"program",p->program);for(size_t i=0;p->argv[i];i++){
  const char *word=p->argv[i];char socket_path[PATH_MAX];if(!strcmp(word,"@HOST_DOCKER_SOCKET@")){const char *home=getenv("HOME");snprintf(socket_path,sizeof socket_path,"%s/.docker/run/docker.sock",home?home:"/var/empty");word=socket_path;}
  json_object_array_add(argv,json_object_new_string(word));}json_object_object_add(action,"argv",argv);text(action,"probeID",p->id);text(action,"context",p->broker?"L1b":"L1a");
 if(!record(r,p->broker?"L1b.admitted":"L1a.admitted",key,action,NULL,0)){json_object_put(action);return NULL;}
 char canonical[PATH_MAX],*raw=NULL;ah_status status=AH_TOOL_UNAVAILABLE;int absent=0,starts=0;
 if(!realpath(p->program,canonical))absent=errno==ENOENT||errno==ENOTDIR;
 else{text(action,"resolvedProgram",canonical);unsigned budget=timeout<p->timeout_ms?timeout:p->timeout_ms;status=p->broker?dc_docker_discovery_probe(p,h,cap,budget,&raw):dc_project_discovery_fixed(r->project,p,h,cap,budget,&raw);starts=status==AH_DONE||status==AH_EXEC_FAILED?1:status==AH_TOOL_UNAVAILABLE||status==AH_INVALID_ARGUMENTS||status==AH_DENIED?0:-1;}
 J *o=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
 if(!json_object_is_type(o,json_type_object)){json_object_put(o);o=json_object_new_object();if(raw)text(o,"output",raw);}
 free(raw);text(o,"state",absent?"absent":status==AH_DONE?"ok":"unknown");text(o,"rule",absent?"fixed-program-ENOENT":status==AH_DONE?"fixed-readonly-probe-completed":"probe-failed-no-absence-inference-no-host-upgrade");
 const char *output=str(o,"output");
 if(output&&status==AH_DONE&&!strcmp(p->parser,"first-line")){size_t n=strcspn(output,"\r\n");if(!n){text(o,"state","unknown");text(o,"rule","empty-version-probe-output");}else json_object_object_add(o,"output",json_object_new_string_len(output,(int)n));output=str(o,"output");}
 if(output&&status==AH_DONE&&!strcmp(p->parser,"absolute-path")&&output[0]!='/'){text(o,"state","unknown");text(o,"rule","probe-path-parser-failed-no-host-upgrade");}
 if(output&&status==AH_DONE&&!strcmp(p->parser,"json")){J *parsed=dunlin_json_parse(output,strlen(output));if(!parsed){text(o,"state","unknown");text(o,"rule","probe-parser-failed-no-host-upgrade");}json_object_put(parsed);}
 char digest[65];dc_sha256(output?output:"",output?strlen(output):0,digest);text(o,"outputSha256",digest);text(o,"parser",p->parser);json_object_object_add(o,"provenance",json_object_get(action));json_object_object_add(o,"observed",json_object_new_uint64(now(r)));json_object_object_add(o,"at",json_object_new_int64((int64_t)time(NULL)*1000));json_object_object_add(o,"ttl_ms",json_object_new_int(600000));json_object_object_add(o,"probeStarts",json_object_new_int(starts));
 if(!record(r,p->broker?"L1b.returned":"L1a.returned",key,action,o,starts)){json_object_put(action);json_object_put(o);return NULL;}if(!strcmp(str(o,"state"),"ok")){const char *why=NULL;J *pin=dc_host_program_identity(p->program,&why);if(pin){json_object_object_add(s->programs,p->program,pin);json_object_object_add(o,"programIdentity",copy(pin));}}
 json_object_put(action);json_object_object_add(s->cache,key,copy(o));return o;
}
static J *schema(void *ctx){dc_discovery_run *r=ctx;J *a=r->base->schema(r->base->ctx);if(!a)return NULL;
 const char *defs[]={"{\"name\":\"capabilities\",\"description\":\"Known host facts only without query (L0; no probes). Use query program:NAME (e.g. program:docker) to locate any installed CLI in /usr/local/bin, /opt/homebrew/bin, /opt/local/bin, /usr/bin, /bin, /usr/sbin or /sbin without running it. Pass returned program to host_exec. Other queries select fixed probes; cached ten minutes, no approval. No argv allowed. For Docker use query docker.version before host_exec, not probe_readonly. Discovery never grants permission.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\"}},\"additionalProperties\":false}}",
 "{\"name\":\"probe_readonly\",\"description\":\"L2 canonical readonly action only. Existing signed command helper, existing filtered workspace snapshot, no HOME grants. Rejected argv/path must use ordinary action; no fallback or approval inside discovery.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"program\":{\"type\":\"string\"},\"argv\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}},\"required\":[\"program\",\"argv\"],\"additionalProperties\":false}}"};
 for(size_t i=0;i<(r->ordinary?1:2);i++){J *entry=json_object_new_object();text(entry,"type","function");json_object_object_add(entry,"function",json_tokener_parse(defs[i]));json_object_array_add(a,entry);}return a;
}
static int valid(J *args){J *argv=get(args,"argv");if(!str(args,"program")||!json_object_is_type(argv,json_type_array)||json_object_array_length(argv)>64)return 0;size_t total=0;for(size_t i=0;i<json_object_array_length(argv);i++){J *v=json_object_array_get_idx(argv,i);if(!json_object_is_type(v,json_type_string)||strlen(json_object_get_string(v))!=(size_t)json_object_get_string_len(v)||(total+=(size_t)json_object_get_string_len(v))>16384)return 0;}return 1;}
static ah_status check(void *ctx,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){dc_discovery_run *r=ctx;int facts=!strcmp(name,"capabilities"),probe=!strcmp(name,"probe_readonly");if(!facts&&!probe)return r->base->check(r->base->ctx,name,args,approval,effect,error,cap);*approval=*effect=0;
 if(r->ordinary&&probe){snprintf(error,cap,"Use capabilities query program:NAME and host_exec for local programs");return AH_DENIED;}
 int ok=json_object_is_type(args,json_type_object)&&(facts?json_object_object_length(args)==(get(args,"query")?1:0)&&(!get(args,"query")||str(args,"query")):json_object_object_length(args)==2&&valid(args));if(!ok){snprintf(error,cap,"Discovery accepts only optional query or exactly program/argv; fixed probes take no argv");return AH_DENIED;}return AH_DONE;
}
static ah_status call(void *ctx,const char *name,J *args,const ah_hooks *h,size_t cap,unsigned timeout,char **out){dc_discovery_run *r=ctx;if(strcmp(name,"capabilities")&&strcmp(name,"probe_readonly"))return r->base->call(r->base->ctx,name,args,h,cap,timeout,out);int approval,effect;char error[256];ah_status status=check(r,name,args,&approval,&effect,error,sizeof error);if(status!=AH_DONE)return message(out,status,error);
 J *o=NULL;if(!strcmp(name,"capabilities")){
  const char *key=str(args,"query");pthread_mutex_lock(&r->catalog->lock);
  if(key)o=query(r,key,h,cap,timeout);else{o=copy(r->facts);
   J *programs=get(o,"programs");for(size_t i=0;i<json_object_array_length(programs);i++){J *row=json_object_array_get_idx(programs,i);const char *path=str(row,"path"),*why=NULL;J *pin=json_object_get_boolean(get(row,"available"))?dc_host_program_identity(path,&why):NULL;if(pin){json_object_object_add(((discovery_session*)r->session)->programs,path,pin);json_object_object_add(row,"programIdentity",copy(pin));}}
J *cache=json_object_new_object();discovery_session *s=r->session;json_object_object_foreach(s->cache,k,v){uint64_t at=json_object_get_uint64(get(v,"observed"));if(now(r)>=at&&now(r)-at<600000)json_object_object_add(cache,k,copy(v));}json_object_object_add(o,"cache",cache);}
  pthread_mutex_unlock(&r->catalog->lock);if(!o)return message(out,AH_DENIED,"Discovery audit unavailable; invocation not authorized");
  if(!record(r,key?"capabilities.result":"L0.returned",key,args,o,0)){json_object_put(o);return message(out,AH_DENIED,"Discovery audit unavailable");}
  if(key&&!strncmp(key,"program:",8)&&str(o,"program")){
   pthread_mutex_lock(&r->catalog->lock);
   json_object_object_add(((discovery_session*)r->session)->programs,str(o,"program"),json_object_get(get(o,"programIdentity")));
   pthread_mutex_unlock(&r->catalog->lock);
  }
 }else{
  J *exec=json_object_new_object();text(exec,"executable",str(args,"program"));json_object_object_add(exec,"argv",json_object_get(get(args,"argv")));
  J *plan=dc_macos_readonly_plan("exec",exec,r->root,NULL),*normalized=copy(args);
  if(!exec||!normalized){json_object_put(exec);json_object_put(plan);json_object_put(normalized);return AH_FAILED;}
  if(plan){J *words=json_object_array_get_idx(plan,0);text(normalized,"program",json_object_get_string(json_object_array_get_idx(words,0)));J *a=json_object_new_array();for(size_t i=1;i<json_object_array_length(words);i++)json_object_array_add(a,json_object_get(json_object_array_get_idx(words,i)));json_object_object_add(normalized,"argv",a);}json_object_put(plan);
  if(!record(r,"L2.admitted","",normalized,NULL,0)){json_object_put(exec);json_object_put(normalized);return message(out,AH_DENIED,"Discovery audit unavailable; helper not dispatched");}
  char *raw=NULL;status=dc_project_discovery_read(r->project,exec,h,cap,timeout,&raw);json_object_put(exec);o=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
  if(!json_object_is_type(o,json_type_object)){json_object_put(o);o=json_object_new_object();text(o,"output",raw);}free(raw);
  text(o,"state",status==AH_DONE?"ok":status==AH_DENIED?"denied":"unknown");text(o,"deniedCategory",status==AH_DENIED?"readonly-argv-or-file-read-admission":status==AH_DONE?"none":"sandbox-readonly-program-or-transport-failure");
  char digest[65];const char *value=str(o,"output");dc_sha256(value?value:"",value?strlen(value):0,digest);text(o,"outputSha256",digest);
  int executed=status==AH_DONE||status==AH_EXEC_FAILED?1:status==AH_DENIED||status==AH_TOOL_UNAVAILABLE?0:-1;
  int saved=record(r,"L2.returned","",normalized,o,executed);json_object_put(normalized);
  if(!saved){json_object_put(o);return message(out,AH_DENIED,"Discovery settlement audit unavailable");}
 }
 const char *raw=json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN|JSON_C_TO_STRING_NOSLASHESCAPE);ah_status result=raw&&strlen(raw)<=cap?message(out,status==AH_DENIED?AH_DENIED:AH_DONE,raw):message(out,AH_BUDGET,"Discovery result exceeds byte window; query one fact");json_object_put(o);return result;
}
int dc_discovery_tools(dc_discovery_run *r,ah_tool_service *out){if(!r||!out||!r->base||!r->catalog||!r->project||!r->turn||!r->root)return 0;r->facts=dc_discovery_facts(r->ordinary?dc_project_default_path(r->project):r->root,r->registered);if(!r->facts)return 0;char raw[PATH_MAX+128],key[65];struct stat st;if(stat(r->root,&st)){dc_discovery_tools_close(r);return 0;}snprintf(raw,sizeof raw,"%s:%s:%llu:%llu",r->turn->chat,r->root,(unsigned long long)st.st_dev,(unsigned long long)st.st_ino);dc_sha256(raw,strlen(raw),key);
 pthread_mutex_lock(&r->catalog->lock);discovery_session *s=r->catalog->sessions;while(s&&strcmp(s->key,key))s=s->next;if(!s){s=calloc(1,sizeof *s);if(s){memcpy(s->key,key,65);s->cache=json_object_new_object();s->programs=json_object_new_object();s->next=r->catalog->sessions;r->catalog->sessions=s;}}r->session=s;
 if(s){J *programs=get(r->facts,"programs");for(size_t i=0;i<json_object_array_length(programs);i++){J *row=json_object_array_get_idx(programs,i);const char *path=str(row,"path"),*why=NULL;J *pin=json_object_get_boolean(get(row,"available"))?dc_host_program_identity(path,&why):NULL;if(pin){json_object_object_add(s->programs,path,pin);json_object_object_add(row,"programIdentity",copy(pin));}}}
 pthread_mutex_unlock(&r->catalog->lock);if(!s){dc_discovery_tools_close(r);return 0;}*out=(ah_tool_service){r,schema,check,call};return 1;
}
J *dc_discovery_program(dc_discovery_run *r,const char *program,const char **error){
 *error="Program not discovered in this session; call capabilities first with the relevant query, then use its absolute program path";
 if(!r||!r->session||!program||program[0]!='/')return NULL;
 pthread_mutex_lock(&r->catalog->lock);J *pin=get(((discovery_session*)r->session)->programs,program);
 if(!pin){json_object_object_foreach(((discovery_session*)r->session)->programs,k,v){(void)k;if(str(v,"resolvedProgram")&&!strcmp(str(v,"resolvedProgram"),program)){pin=v;break;}}}
 J *out=pin?copy(pin):NULL;pthread_mutex_unlock(&r->catalog->lock);
 if(out&&!dc_host_program_matches(out,error)){json_object_put(out);return NULL;}if(out)*error=NULL;return out;
}
void dc_discovery_tools_close(dc_discovery_run *r){if(r){json_object_put(r->facts);r->facts=NULL;}}
#endif
