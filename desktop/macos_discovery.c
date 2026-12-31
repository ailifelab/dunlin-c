#ifdef __APPLE__
#include "remote_ssh.h"
#include "macos_discovery.h"
#include "macos_host_exec_policy.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/readonly_command.h"
#include "../dunlin-compact/plugins/model/protocol_internal.h"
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
static int advertised(J *tools,const char *name){
 if(!json_object_is_type(tools,json_type_array))return 0;
 for(size_t i=0;i<json_object_array_length(tools);i++){
  const char *candidate=str(get(json_object_array_get_idx(tools,i),"function"),"name");
  if(candidate&&!strcmp(candidate,name))return 1;
 }
 return 0;
}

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
J *dc_discovery_tool_schema(void *ctx){dc_discovery_run *r=ctx;J *a=r->base->schema(r->base->ctx);if(!a)return NULL;
 const char *defs[]={"{\"name\":\"capabilities\",\"description\":\"Known host facts only without query (L0; no probes). Use query program:NAME (e.g. program:docker) to locate any installed CLI in /usr/local/bin, /opt/homebrew/bin, /opt/local/bin, /usr/bin, /bin, /usr/sbin or /sbin without running it. Pass returned program to host_exec. Other queries select fixed probes; cached ten minutes, no approval. No argv allowed. host_exec also discovers installed programs directly. Discovery never grants permission.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"query\":{\"type\":\"string\"}},\"additionalProperties\":false}}",
 "{\"name\":\"probe_readonly\",\"description\":\"L2 canonical readonly action only. Existing signed command helper, existing filtered workspace snapshot, no HOME grants. Rejected argv/path must use ordinary action; no fallback or approval inside discovery.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"program\":{\"type\":\"string\"},\"argv\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}}},\"required\":[\"program\",\"argv\"],\"additionalProperties\":false}}"};
 for(size_t i=0;i<(r->ordinary?1:2);i++){J *entry=json_object_new_object();text(entry,"type","function");json_object_object_add(entry,"function",json_tokener_parse(defs[i]));json_object_array_add(a,entry);}return a;
}
static int valid(J *args){J *argv=get(args,"argv");if(!str(args,"program")||!json_object_is_type(argv,json_type_array)||json_object_array_length(argv)>64)return 0;size_t total=0;for(size_t i=0;i<json_object_array_length(argv);i++){J *v=json_object_array_get_idx(argv,i);if(!json_object_is_type(v,json_type_string)||strlen(json_object_get_string(v))!=(size_t)json_object_get_string_len(v)||(total+=(size_t)json_object_get_string_len(v))>16384)return 0;}return 1;}
static ah_status check(void *ctx,const char *name,J *args,int *approval,int *effect,char *error,size_t cap){dc_discovery_run *r=ctx;int facts=!strcmp(name,"capabilities"),probe=!strcmp(name,"probe_readonly");if(!facts&&!probe)return r->base->check(r->base->ctx,name,args,approval,effect,error,cap);*approval=*effect=0;
 if(r->ordinary&&probe){snprintf(error,cap,"Use host_exec with a local program and literal argv");return AH_DENIED;}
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
 pthread_mutex_unlock(&r->catalog->lock);if(!s){dc_discovery_tools_close(r);return 0;}*out=(ah_tool_service){r,dc_discovery_tool_schema,check,call};return 1;
}
/* 每个调用独立校验超时，不能让一次短超时影响同批其他命令。 */
static J *command_words(const char *name,J *args,unsigned *timeout){
 if(!json_object_is_type(args,json_type_object))return NULL;
 J *limit=get(args,"timeout_ms");
 if(limit){
  int64_t value=json_object_get_int64(limit);
  if(!json_object_is_type(limit,json_type_int)||value<1||value>3600000||value>*timeout)return NULL;
  *timeout=(unsigned)value;
 }
 int fields=json_object_object_length(args)-(limit!=NULL);
 if(!strcmp(name,"shell")){
  const char *command=str(args,"command");
  return fields==1?dc_literal_broker_words(command):NULL;
 }
 if(fields!=2)return NULL;
 if(!strcmp(name,"exec"))return dc_literal_command_argv(name,args);
 const char *program=str(args,"program");
 if(!program||!get(args,"argv"))return NULL;
 J *direct=json_object_new_object();
 if(!direct)return NULL;
 text(direct,"executable",program);
 json_object_object_add(direct,"argv",json_object_get(get(args,"argv")));
 J *words=dc_literal_command_argv("exec",direct);
 json_object_put(direct);
 return words;
}

static J *installed_command(dc_command_routes *routes,const char *name,J *args,J *words){
 if(dc_project_keeps_command(routes->project,name,args))return NULL;
 const char *program=json_object_get_string(json_object_array_get_idx(words,0));
 J *found=discover_cli(program);
 const char *path=str(found,"program");
 J *result=NULL;
 const char *resolved=str(get(found,"programIdentity"),"resolvedProgram");
 if(path&&!json_object_array_del_idx(words,0,1)&&dc_host_literal_argv(resolved,words)){
  result=json_object_new_object();
  if(result){
   text(result,"program",path);
   if(get(args,"timeout_ms"))json_object_object_add(result,"timeout_ms",json_object_get(get(args,"timeout_ms")));
   json_object_object_add(result,"argv",json_object_get(words));
  }
 }
 json_object_put(found);
 return result;
}

int dc_ssh_alias_mentioned(const char *input,const char *name){
    const char token[]="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";
    if(!input||!name||!*name||strlen(name)>64||name[strspn(name,token)])return 0;
    size_t n=strlen(name);
    for(const char *p=input;(p=strstr(p,name));p+=n){
        if(p>input&&strchr(token,p[-1]))continue;
        if(p[n]&&strchr(token,p[n])&&!(p[n]=='.'&&(!p[n+1]||!strchr(token,p[n+1]))))continue;
        return 1;
    }
    return 0;
}

static const char *mentioned_target(dc_command_routes *routes){
    const char *found=NULL;
    if(!routes->user_input||!json_object_is_type(routes->targets,json_type_array))return NULL;
    for(size_t i=0;i<json_object_array_length(routes->targets);i++){
        const char *name=str(json_object_array_get_idx(routes->targets,i),"name");
        if(!dc_ssh_alias_mentioned(routes->user_input,name))continue;
        if(found)return NULL;
        found=name;
    }
    return found;
}

/* 部分模型把 JSON 字符串再编码一次。仅剥离一对完整外引号，不解释转义或脚本。 */
static const char *proposal_string(J *obj,const char *field){
    const char *value=str(obj,field);
    if(!value||*value!='"')return value;
    size_t n=strlen(value);
    if(n<3||strpbrk(value+1,"\\\"\r\n")!=value+n-1||value[n-1]!='"')return NULL;
    J *decoded=json_object_new_string_len(value+1,(int)n-2);
    if(!decoded)return NULL;
    json_object_object_add(obj,field,decoded);
    return str(obj,field);
}

/* 仅规范化单文件提案。没有传输提案时绝不根据聊天内容发起上传。
 * 校验字段全集后才可补全默认值，连接参数、命令、混合操作不能被丢弃。 */
static J *single_upload(dc_command_routes *routes,J *args,unsigned timeout){
    if(!json_object_is_type(args,json_type_object)||routes->ordinary)return NULL;
    J *wrapped=NULL,*result=NULL;
    const char *target=proposal_string(args,"target");
    if(target&&target[0]=='{'&&json_object_object_length(args)==1){
        wrapped=dunlin_json_parse(target,strlen(target));
        if(!json_object_is_type(wrapped,json_type_object)||get(wrapped,"target"))goto done;
        args=wrapped;
        target=NULL;
    }
    J *body=get(args,"upload"),*limit=get(args,"timeout_ms");
    int outer=(get(args,"target")!=NULL)+(limit!=NULL);
    if(body){
        if(!json_object_is_type(body,json_type_object)||json_object_object_length(args)!=outer+1)goto done;
    }else body=args;
    const char *source=proposal_string(body,"source"),*path=proposal_string(body,"path");
    if(!source||!*source||json_object_object_length(body)!=(body==args?outer:0)+1+(path!=NULL))goto done;
    if(!target&&!get(args,"target"))target=mentioned_target(routes);
    if(!target||!*target)goto done;
    /* 自然语言只点名主机时，临时文件由宿主命名，避免模型重试换名。
     * 保留明确的绝对路径、子目录和原文中的路径约束，不把越界路径变成有效提案。 */
    const char *alias=mentioned_target(routes);
    int implicit=alias&&!strcmp(alias,target)&&!strpbrk(routes->user_input,"/{")&&
        path&&*path&&!strstr(path,"..")&&!strpbrk(path,"\r\n")&&
        ((*path!='/'&&strstr(path,"/tmp/"))||
         (!strncmp(path,"/tmp/",5)&&!strchr(path+5,'/')&&dc_project_script_input_allowed(path+5)));
    char dest[320];
    if(!path||implicit){
        if(!routes->turn||!routes->turn->run||!*routes->turn->run)goto done;
        char hash[65];
        char key[8192];
        int len=snprintf(key,sizeof key,"%s:%s",routes->turn->run,source);
        if(len<0||(size_t)len>=sizeof key)goto done;
        dc_sha256(key,(size_t)len,hash);
        const char *base=strrchr(source,'/');
        int n=snprintf(dest,sizeof dest,"/tmp/%.16s-%s",hash,base?base+1:source);
        if(n<0||(size_t)n>=sizeof dest)goto done;
        path=dest;
    }
    J *upload=json_object_new_object();
    if(!upload)goto done;
    text(upload,"source",source);
    text(upload,"path",path);
    result=json_object_new_object();
    if(!result){json_object_put(upload);goto done;}
    text(result,"target",target);
    json_object_object_add(result,"upload",upload);
    json_object_object_add(result,"timeout_ms",limit?json_object_get(limit):json_object_new_int64(timeout));
done:
    json_object_put(wrapped);
    return result;
}

/* 用户给出单个可解析的调用时，沿用命令解析器和登记快照。
 * 不做编辑距离匹配，不把历史、模型生成的命令或任意路径片段当作授权。 */
static J *explicit_upload(dc_command_routes *routes){
 const char *input=routes->user_input;
 if(!input||!*input||!routes->targets)return NULL;
 const char *start=strchr(input,'{');
 J *words=NULL,*args=NULL;
 if(start){
  const char *end=strrchr(start,'}');
  if(!end||end-start>=16384)return NULL;
  args=dunlin_json_parse(start,(size_t)(end-start)+1);
  if(!json_object_is_type(args,json_type_object)){json_object_put(args);return NULL;}
  if(str(args,"target")&&get(args,"upload")&&
     json_object_object_length(args)==2+(get(args,"timeout_ms")!=NULL))return args;
  unsigned limit=3600000;
  const char *tool=get(args,"command")?"shell":get(args,"program")?"host_exec":"exec";
  words=command_words(tool,args,&limit);
 }else if(strlen(input)<=16384)words=dc_literal_broker_words(input);
 J *spec=dc_registered_command(routes->targets,words,0);
 json_object_put(words);
 json_object_put(args);
 if(!get(spec,"upload")){json_object_put(spec);return NULL;}
 return spec;
}

/* 同一会话、运行、登记版本和上传参数才可引用原任务。授权编号关联已提交提案，
 * 只读回执不推断任务成功，也不允许用旧任务重新派发。 */
static J *prior_upload_job(dc_command_routes *routes,J *args){
 const dc_file_history_run *turn=routes->turn;
 const char *alias=str(args,"target");
 if(!turn||!turn->run||!*turn->run||!alias)return NULL;
 static const char sql[]=
  "SELECT a.id,t.arguments FROM tool_records t JOIN ssh_broker_audit a "
  "ON a.chat=t.chat AND a.grant_id=t.grant_id JOIN remote_hosts h "
  "ON h.name=a.target AND h.revision=a.target_revision "
  "WHERE t.chat=? AND t.run=? AND t.name='ssh_exec' AND t.stage='committed' "
  "AND t.historical=0 AND a.target=? AND instr(a.command_summary,' upload ')>0 "
  "AND (a.state='admitted' OR (a.state='returned' AND a.ssh_spawned=1 AND a.exit_code=0))";
 sqlite3_stmt *q=NULL;
 if(sqlite3_prepare_v2(turn->store->db,sql,-1,&q,NULL)!=SQLITE_OK)return NULL;
 sqlite3_bind_text(q,1,turn->chat,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,2,turn->run,-1,SQLITE_TRANSIENT);
 sqlite3_bind_text(q,3,alias,-1,SQLITE_TRANSIENT);
 J *read=NULL;
 while(sqlite3_step(q)==SQLITE_ROW){
  const char *raw=(const char *)sqlite3_column_text(q,1);
  J *previous=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
  int match=json_object_equal(get(previous,"upload"),get(args,"upload"));
  json_object_put(previous);
  if(!match)continue;
  read=json_object_new_object();
  if(read)text(read,"job_id",(const char *)sqlite3_column_text(q,0));
  break;
 }
 sqlite3_finalize(q);
 return read;
}

static void route_upload(dc_command_routes *routes,J *fn,J *args,J *tools){
 J *upload=get(args,"upload");
 if(!str(args,"target")||!str(upload,"path")||json_object_object_length(args)!=3||
    json_object_object_length(upload)!=2||!get(args,"timeout_ms"))return;
 J *spec=explicit_upload(routes);
 J *wanted=get(spec,"upload");
 if(str(wanted,"path")&&json_object_equal(get(spec,"target"),get(args,"target"))&&
    ((str(upload,"source")&&json_object_equal(get(upload,"source"),get(wanted,"source")))||
     (get(upload,"files")&&json_object_equal(get(upload,"files"),get(wanted,"files"))))){
  /* 先绑定原文中的目的路径，再走常规参数、授权及独占创建检查。 */
  text(upload,"path",str(wanted,"path"));
  text(fn,"arguments",json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN));
 }
 json_object_put(spec);
 J *read=advertised(tools,"job_output")?prior_upload_job(routes,args):NULL;
 if(read){
  text(fn,"arguments",json_object_to_json_string_ext(read,JSON_C_TO_STRING_PLAIN));
  text(fn,"name","job_output");
  json_object_put(read);
 }
}

/* 只在新提案上保存入口与实际执行参数。工具日志、审批和恢复始终使用执行记录。 */
static void remember_upload(dc_command_routes *routes,const char *id,J *original,J *actual){
 if(!id||!*id||!original||!str(actual,"name")||strcmp(str(actual,"name"),"ssh_exec"))return;
 if(!routes->origins)routes->origins=json_object_new_object();
 if(!routes->origins)return;
 J *pair=json_object_new_object();
 if(!pair)return;
 json_object_object_add(pair,"original",json_object_get(original));
 json_object_object_add(pair,"actual",copy(actual));
 json_object_object_add(routes->origins,id,pair);
}

static int route_args_equal(const char *left,const char *right){
 J *a=left?dunlin_json_parse(left,strlen(left)):NULL,*b=right?dunlin_json_parse(right,strlen(right)):NULL;
 int equal=a&&b&&json_object_equal(a,b);
 if(a)json_object_put(a);if(b)json_object_put(b);
 return equal;
}
static int route_calls_equal(J *left,J *right){
 if(!json_object_is_type(left,json_type_array)||!json_object_is_type(right,json_type_array))return 0;
 size_t count=json_object_array_length(left);
 if(count!=json_object_array_length(right))return 0;
 for(size_t i=0;i<count;i++){
  J *a=json_object_array_get_idx(left,i),*b=json_object_array_get_idx(right,i);
  J *fa=get(a,"function"),*fb=get(b,"function");
  const char *ia=str(a,"id"),*ib=str(b,"id"),*na=str(fa,"name"),*nb=str(fb,"name");
  const char *aa=str(fa,"arguments"),*ab=str(fb,"arguments");
  if(!ia||!ib||strcmp(ia,ib)||!na||!nb||strcmp(na,nb)||!aa||!ab||!route_args_equal(aa,ab))return 0;
 }
 return 1;
}
/* 旧版本路由改写只更新了 tool_calls，没有同步 provider 原生续接胶囊，导致
 * 下一次严格续接校验拒绝已保存历史。仅在能对原生调用重放同一路由并得到
 * 完全相同的 tool_calls 时才修复请求副本；无法证明来自路由的差异继续拒绝。 */
static void route_repair_capsules(const dc_command_routes *routes,J **view,J *tools){
 if(!routes||!view||!json_object_is_type(*view,json_type_array)||!json_object_is_type(tools,json_type_array))return;
 size_t count=json_object_array_length(*view);
 for(size_t i=0;i<count;i++){
  J *msg=json_object_array_get_idx(*view,i),*stored=get(msg,"tool_calls");
  if(str(msg,"role")==NULL||strcmp(str(msg,"role"),"assistant")||!get(msg,"_dunlin_provider")||
     !json_object_is_type(stored,json_type_array)||!json_object_array_length(stored))continue;
  J *native=ahp_native_tool_calls(msg);
  if(!native)continue;
  size_t calls=json_object_array_length(stored);
  if(json_object_array_length(native)!=calls){json_object_put(native);continue;}
  for(size_t j=0;j<calls;j++){
   J *target=json_object_array_get_idx(native,j),*source=json_object_array_get_idx(stored,j);
   if(!target)break;
   const char *id=str(source,"id");
   if(id)json_object_object_add(target,"id",json_object_new_string(id));
  }
  if(route_calls_equal(native,stored)){json_object_put(native);continue;}
  J *answer=json_object_new_object();
  if(!answer){json_object_put(native);continue;}
  json_object_object_add(answer,"tool_calls",native);
  dc_command_routes dry=*routes;dry.origins=NULL;
  dc_route_commands(&dry,answer,tools,3600000);
  json_object_put(dry.origins);
  int same=route_calls_equal(get(answer,"tool_calls"),stored);
  json_object_put(answer);
  if(!same)continue;
  J *fixed=copy(msg);
  if(!fixed)continue;
  if(!ahp_sync_native_calls(fixed)||json_object_array_put_idx(*view,i,fixed))json_object_put(fixed);
 }
}

void dc_route_model_view(const dc_command_routes *routes,J **view,J *tools){
 if(!routes||!view||!json_object_is_type(*view,json_type_array))return;
 if(routes->origins){
  J *result=NULL;
  size_t count=json_object_array_length(*view);
  for(size_t i=count;i>0;i--){
   J *msg=json_object_array_get_idx(*view,i-1);
   const char *role=str(msg,"role");
   if(role&&!strcmp(role,"user"))break;
   J *calls=get(msg,"tool_calls"),*changed=NULL;
   if(!role||strcmp(role,"assistant")||!json_object_is_type(calls,json_type_array))continue;
   /* 原生续接胶囊已经同步为实际路由调用；再恢复入口参数会与胶囊不一致。 */
   if(get(msg,"_dunlin_provider"))continue;
   for(size_t j=0;j<json_object_array_length(calls);j++){
    J *call=json_object_array_get_idx(calls,j);
    const char *id=str(call,"id");
    J *pair=id?get(routes->origins,id):NULL,*original=get(pair,"original");
    if(!original||!advertised(tools,str(original,"name"))||
       !json_object_equal(get(pair,"actual"),get(call,"function")))continue;
    if(!result){
     result=json_object_new_array();
     if(!result)return;
     for(size_t k=0;k<count;k++){
      J *entry=json_object_get(json_object_array_get_idx(*view,k));
      if(json_object_array_add(result,entry)){json_object_put(entry);json_object_put(result);return;}
     }
    }
    if(!changed){
     changed=copy(msg);
     if(!changed||json_object_array_put_idx(result,i-1,changed)){
      json_object_put(changed);json_object_put(result);return;
     }
    }
    J *item=json_object_array_get_idx(get(changed,"tool_calls"),j);
    json_object_object_add(item,"function",json_object_get(original));
   }
  }
  if(result){json_object_put(*view);*view=result;}
 }
 route_repair_capsules(routes,view,tools);
}

void dc_route_commands(void *context,J *answer,J *tools,unsigned timeout){
 dc_command_routes *routes=context;
 J *calls=get(answer,"tool_calls");
 if(!json_object_is_type(calls,json_type_array))return;
 int local=advertised(tools,"host_exec"),remote=advertised(tools,"ssh_exec");
 if(!local&&!remote)return;
 for(size_t i=0;i<json_object_array_length(calls);i++){
  J *fn=get(json_object_array_get_idx(calls,i),"function");
  const char *name=str(fn,"name"),*raw=str(fn,"arguments");
  if(!name||!raw)continue;
  /* 普通聊天只提供代理。兼容旧工具名时仍须有当前回合的目标能力。 */
  if(!advertised(tools,name)&&!(routes->ordinary&&local&&remote))continue;
  if((!strcmp(name,"job_status")||!strcmp(name,"job_output"))&&advertised(tools,name)){
   /* 只归一化只读查询的完整标识，不猜测截断的 ID，取消操作仍要求原始参数。 */
   J *query=dunlin_json_parse(raw,strlen(raw));
   const char *id=proposal_string(query,"job_id");
   if(id&&strlen(id)==64&&strspn(id,"0123456789abcdef")==64)
    text(fn,"arguments",json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN));
   json_object_put(query);
   continue;
  }
  if(remote&&!strcmp(name,"ssh_exec")){
   J *direct=dunlin_json_parse(raw,strlen(raw));
   J *normalized=single_upload(routes,direct,timeout);
   if(normalized)text(fn,"arguments",json_object_to_json_string_ext(normalized,JSON_C_TO_STRING_PLAIN));
   if(normalized||get(direct,"upload"))route_upload(routes,fn,normalized?normalized:direct,tools);
   json_object_put(normalized);
   json_object_put(direct);
   continue;
  }
  int host=!strcmp(name,"host_exec");
  if(!host&&strcmp(name,"shell")&&strcmp(name,"exec"))continue;
  J *args=dunlin_json_parse(raw,strlen(raw));
  unsigned budget=timeout;
  J *words=command_words(name,args,&budget);
  if(words&&json_object_array_length(words)){
   J *inner=NULL;
   if(json_object_array_length(words)==3&&
      !strcmp(json_object_get_string(json_object_array_get_idx(words,0)),"/bin/sh")&&
      !strcmp(json_object_get_string(json_object_array_get_idx(words,1)),"-c"))
    inner=dc_literal_broker_words(json_object_get_string(json_object_array_get_idx(words,2)));
   J *mapped=remote?dc_registered_command(routes->targets,inner?inner:words,budget):NULL;
   json_object_put(inner);
   const char *broker="ssh_exec";
   if(!mapped&&local&&!host){
    broker="host_exec";
    mapped=installed_command(routes,name,args,words);
   }
   if(mapped){
    J *original=get(mapped,"upload")?copy(fn):NULL;
    text(fn,"arguments",json_object_to_json_string_ext(mapped,JSON_C_TO_STRING_PLAIN));
    text(fn,"name",broker);
    if(get(mapped,"upload"))route_upload(routes,fn,mapped,tools);
    if(original)remember_upload(routes,str(json_object_array_get_idx(calls,i),"id"),original,fn);
    json_object_put(original);
    json_object_put(mapped);
   }
  }
  json_object_put(words);
  json_object_put(args);
 }
}

/* 发现和执行可在一次请求内完成。已有身份失效时必须显式重新发现，禁止自动换程序。 */
static J *resolve_program(dc_discovery_run *r,const char *program,int discover,const char **error){
    *error="Use an installed CLI name or absolute path. Check capabilities with program:NAME.";
    if(!r||!r->session||!program||!*program||strlen(program)>=PATH_MAX)return NULL;
    discovery_session *session=r->session;
    pthread_mutex_lock(&r->catalog->lock);
    J *pin=get(session->programs,program);
    if(!pin&&program[0]=='/'){
        json_object_object_foreach(session->programs,key,value){
            (void)key;
            const char *resolved=str(value,"resolvedProgram");
            if(resolved&&!strcmp(resolved,program)){pin=value;break;}
        }
    }
    if(!pin&&discover){
        J *result=discover_cli(program);
        const char *path=str(result,"program");
        J *identity=get(result,"programIdentity");
        if(path&&identity){
            pin=get(session->programs,path);
            if(!pin){
                char query_name[PATH_MAX+8];
                snprintf(query_name,sizeof query_name,"program:%s",program);
                if(record(r,"host_exec.discovery",query_name,NULL,result,0)&&
                   !json_object_object_add(session->programs,path,json_object_get(identity))){
                    pin=identity;
                }else *error="Discovery audit unavailable. Check capabilities before dispatch.";
            }
        }else if(str(result,"rule")&&!strcmp(str(result,"rule"),"use-registered-ssh_exec-for-remote-hosts")){
            *error="Use ssh_exec with a registered target for remote commands.";
        }
        json_object_put(result);
    }
    J *owned=copy(pin);
    pthread_mutex_unlock(&r->catalog->lock);
    if(!owned)return NULL;
    if(!dc_host_program_matches(owned,error)){
        json_object_put(owned);
        return NULL;
    }
    *error=NULL;
    return owned;
}
J *dc_discovery_program(dc_discovery_run *r,const char *program,const char **error){
    return resolve_program(r,program,0,error);
}
J *dc_discovery_resolve_cli(dc_discovery_run *r,const char *program,const char **error){
    return resolve_program(r,program,1,error);
}
void dc_discovery_tools_close(dc_discovery_run *r){if(r){json_object_put(r->facts);r->facts=NULL;}}
#endif
