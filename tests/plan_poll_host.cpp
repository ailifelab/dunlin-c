// Independent POSIX C++ host. Real account component; injected vault/HTTP/clock.
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <json-c/json.h>
#include <curl/curl.h>
#ifdef DUNLIN_LEGACY_HEADER_C_WRAPPER
extern "C" {
#endif
#include "dunlin/plan_account.h"
#ifdef DUNLIN_LEGACY_HEADER_C_WRAPPER
}
#endif
static std::atomic<uint64_t> tick{1000000};
// Only account.c's OS clock call is redirected by its compile flag. Other
// dependencies keep their real OS clocks; no production source is patched.
extern "C" int dc_host_clock_gettime(clockid_t id,struct timespec *out) {
 if(id!=CLOCK_MONOTONIC)return clock_gettime(id,out);
 uint64_t ms=tick.load();out->tv_sec=ms/1000;out->tv_nsec=(ms%1000)*1000000;return 0;
}
static std::string text(json_object *o,const char *k){json_object *v=nullptr;return o&&json_object_object_get_ex(o,k,&v)&&json_object_is_type(v,json_type_string)?json_object_get_string(v):"";}
static bool boolean(json_object *o,const char *k){json_object *v=nullptr;return o&&json_object_object_get_ex(o,k,&v)&&json_object_get_boolean(v);}
struct Outcome {long status;const char *body;uint64_t elapsed=0;bool block=false;};
struct Host {
 std::string directory,kind;dc_plan_account *account=nullptr;std::map<std::string,std::string> values;std::vector<Outcome> responses;
 size_t calls=0;unsigned interval=1,expires=600;bool fail_save=false,fail_load=false,entered=false,released=false;std::mutex mutex;std::condition_variable changed;
 static int load(void *raw,const char *key,char **out){auto &h=*static_cast<Host*>(raw);if(h.fail_load){*out=nullptr;return 0;}auto it=h.values.find(key);*out=it==h.values.end()?nullptr:strdup(it->second.c_str());return 1;}
 static int save(void *raw,const char *key,const char *value){auto &h=*static_cast<Host*>(raw);if(h.fail_save)return 0;if(value)h.values[key]=value;else h.values.erase(key);return 1;}
 static char *http(void *raw,const char *method,const char *url,const char *bearer,const char *body,long *status){
  auto &h=*static_cast<Host*>(raw);assert(!strcmp(method,"POST")&&!bearer&&body);
  if(strstr(url,"/device_authorization")){
   assert(!strcmp(url,"https://auth.kimi.com/api/oauth/device_authorization"));*status=200;
   std::string r="{\"device_code\":\"OWNED_DEVICE_SECRET\",\"user_code\":\"OWNED-CODE\",\"verification_uri_complete\":\"https://www.kimi.com/code/login?user_code=OWNED-CODE\",\"expires_in\":"+std::to_string(h.expires)+",\"interval\":"+std::to_string(h.interval)+"}";return strdup(r.c_str());
  }
  assert(!strcmp(url,h.kind=="kimi"?"https://auth.kimi.com/api/oauth/token":"https://auth.openai.com/api/accounts/oauth/token"));assert(h.calls<h.responses.size());Outcome r=h.responses[h.calls++];
  if(r.block){std::unique_lock<std::mutex> lock(h.mutex);h.entered=true;h.changed.notify_all();h.changed.wait(lock,[&]{return h.released;});}
  tick.fetch_add(r.elapsed);*status=r.status;return r.body?strdup(r.body):nullptr;
 }
 explicit Host(const char *name="kimi"):kind(name){const char *base=getenv("DUNLIN_PLAN_HOST_TMP");assert(base);std::string pattern=std::string(base)+"/account-XXXXXX";std::vector<char> path(pattern.begin(),pattern.end());path.push_back(0);assert(mkdtemp(path.data()));directory=path.data();dc_plan_vault v{this,load,save};dc_plan_http transport{this,http};account=dc_plan_account_open(directory.c_str(),name,&v,&transport);assert(account);}
 ~Host(){dc_plan_account_close(account);std::string path=directory+"/.dunlin-plan-"+kind+".lock";assert(!unlink(path.c_str()));assert(!rmdir(directory.c_str()));}
 json_object *request(const char *op){std::string q="{\"op\":\""+std::string(op)+"\"}";char *raw=dc_plan_account_request(account,q.c_str());assert(raw);assert(!strstr(raw,"OWNED_DEVICE_SECRET")&&!strstr(raw,"OWNED_ACCESS_SECRET")&&!strstr(raw,"OWNED_REFRESH_SECRET"));json_object *reply=json_tokener_parse(raw),*data=nullptr;free(raw);assert(reply&&boolean(reply,"ok")&&json_object_object_get_ex(reply,"data",&data));json_object_get(data);json_object_put(reply);return data;}
 std::string phase(){auto *s=request("state");std::string p=text(s,"phase");json_object_put(s);return p;}
 std::string error(){auto *s=request("state");std::string p=text(s,"error");json_object_put(s);return p;}
 void begin(){auto *s=request("begin");assert(text(s,"phase")=="waiting-browser");json_object_put(s);}
 void poll(){auto *s=request("poll");json_object_put(s);}
 void advance(uint64_t ms){tick.fetch_add(ms);}
 size_t credentials()const{size_t n=0;for(auto &v:values)if(v.second.find("access_token")!=std::string::npos)n++;return n;}
};
static const char *token="{\"access_token\":\"OWNED_ACCESS_SECRET\",\"refresh_token\":\"OWNED_REFRESH_SECRET\",\"token_type\":\"Bearer\",\"expires_in\":3600}";
static void timeout_success(){
 Host h;h.responses={{0,nullptr},{400,"{\"error\":\"authorization_pending\"}"},{200,token}};h.begin();h.poll();assert(h.calls==0);h.advance(1000);h.poll();assert(h.phase()=="waiting-browser");assert(h.credentials()==0);
 h.advance(1999);h.poll();assert(h.calls==1);h.advance(1);h.poll();assert(h.phase()=="waiting-browser"&&h.calls==2);h.advance(1999);h.poll();assert(h.calls==2);h.advance(1);h.poll();assert(h.phase()=="succeeded"&&h.credentials()==1&&h.calls==3);h.poll();assert(h.calls==3);
 puts("PASS connection timeout preserves same authorization; exponential delay, recovery, token validation/save exactly once");
}
static void retryable(){for(long status:{0L,408L,429L,500L,502L,503L,504L,599L}){
 Host h;h.responses={{status,"{}"},{400,"{\"error\":\"authorization_pending\"}"}};h.begin();h.advance(1000);h.poll();assert(h.phase()=="waiting-browser"&&h.credentials()==0);h.advance(1999);h.poll();assert(h.calls==1);h.advance(1);h.poll();assert(h.calls==2&&h.phase()=="waiting-browser");
 }
 {Host h;h.responses={{503,"{\"error\":{\"message\":\"OWNED_DEVICE_SECRET\"}}"}};h.begin();h.advance(1000);h.poll();assert(h.phase()=="waiting-browser"&&h.credentials()==0);}
 puts("PASS transport/retryable HTTP without OAuth error backs off; no early poll or new credential");}
static void terminal(){for(const char *error:{"access_denied","expired_token","invalid_grant","invalid_client","invalid_request","unsupported_grant_type","server_error","temporarily_unavailable","OWNED_DEVICE_SECRET"}){
 Host h;std::string body="{\"error\":\""+std::string(error)+"\"}";h.responses={{503,body.c_str()}};h.begin();h.advance(1000);h.poll();assert(h.phase()=="failed"&&h.credentials()==0);h.advance(100000);h.poll();assert(h.calls==1);
 auto *diagnostic=h.request("state");json_object *http=nullptr;assert(json_object_object_get_ex(diagnostic,"pollHTTPStatus",&http)&&json_object_get_int(http)==503);assert(text(diagnostic,"pollError")==(!strcmp(error,"OWNED_DEVICE_SECRET")?"other":error));json_object_put(diagnostic);
 if(!strcmp(error,"access_denied"))assert(h.error()=="plan_authorization_denied");if(!strcmp(error,"expired_token"))assert(h.error()=="plan_login_expired");
 }puts("PASS terminal OAuth errors stop even on retryable HTTP; no secret reflection");}
static void slowdown(){Host h;h.interval=60;h.responses={{400,"{\"error\":\"slow_down\"}"},{400,"{\"error\":\"authorization_pending\"}"}};h.begin();h.advance(60000);h.poll();assert(h.phase()=="waiting-browser");h.advance(64999);h.poll();assert(h.calls==1);h.advance(1);h.poll();assert(h.calls==2&&h.phase()=="waiting-browser");puts("PASS slow_down adds five seconds beyond sixty without false expiry");}
static void expiry(){
 {Host h;h.expires=3;h.responses={{0,nullptr}};h.begin();h.advance(1000);h.poll();assert(h.phase()=="waiting-browser");h.advance(1999);h.poll();assert(h.calls==1);h.advance(1);h.poll();assert(h.error()=="plan_login_expired"&&h.credentials()==0&&h.calls==1);}
 for(long status:{0L,200L}){Host h;h.expires=3;h.responses={{status,status==200?token:nullptr,3000}};h.begin();h.advance(1000);h.poll();assert(h.error()=="plan_login_expired"&&h.credentials()==0);}
 puts("PASS actual provider deadline bounds retries and rejects late successful token");
}
static void cancel_and_retain(){
 Host h;h.responses={{200,token},{0,nullptr}};h.begin();h.advance(1000);h.poll();assert(h.credentials()==1);auto old=h.values;
 h.begin();h.advance(1000);h.poll();assert(h.phase()=="waiting-browser"&&h.values==old);dc_plan_account_cancel(h.account);h.poll();assert(h.phase()=="cancelled"&&h.values==old&&h.calls==2);
 puts("PASS cancellation while backoff preserves old working connection and stops polls");
 {Host pending;pending.responses={{200,token,0,true}};pending.begin();pending.advance(1000);std::thread worker([&]{pending.poll();});{std::unique_lock<std::mutex> lock(pending.mutex);pending.changed.wait(lock,[&]{return pending.entered;});}dc_plan_account_cancel(pending.account);{std::lock_guard<std::mutex> lock(pending.mutex);pending.released=true;}pending.changed.notify_all();worker.join();assert(pending.phase()=="cancelled"&&pending.credentials()==0);}
 puts("PASS concurrent cancellation during HTTP refuses late token and persistence");
}
static void vault_pause(){Host h;h.responses={{200,token}};h.begin();h.fail_load=true;h.advance(1000);h.poll();assert(h.phase()=="waiting-browser"&&h.calls==0&&h.credentials()==0);assert(h.error()=="plan_storage_unavailable");h.fail_load=false;h.advance(999);h.poll();assert(h.calls==0);h.advance(1);h.poll();assert(h.phase()=="succeeded"&&h.credentials()==1&&h.calls==1);puts("PASS unavailable vault pauses device redemption; recovery resumes same grant exactly once");}
static void invalid_token_storage(){
 for(bool fail:{false,true}){Host h;h.responses={{200,fail?token:"{}"}};h.begin();h.advance(1000);h.fail_save=fail;h.poll();assert(h.phase()=="failed"&&h.credentials()==0);h.advance(10000);h.poll();assert(h.calls==1);}
 puts("PASS malformed token or vault save failure is terminal and cannot become success");
}
static std::string query_value(const std::string &url,const char *key){std::string pattern=std::string(key)+"=";size_t start=url.find(pattern);assert(start!=std::string::npos);start+=pattern.size();size_t end=url.find('&',start);std::string raw=url.substr(start,end==std::string::npos?end:end-start);CURL *curl=curl_easy_init();int len=0;char *out=curl_easy_unescape(curl,raw.c_str(),(int)raw.size(),&len);assert(out);std::string result(out,len);curl_free(out);curl_easy_cleanup(curl);return result;}
static void openai_no_replay(){
 Host h("chatgpt");h.responses={{0,nullptr}};auto *begin=h.request("begin");assert(text(begin,"phase")=="waiting-browser");auto url=text(begin,"browserURL");json_object_put(begin);std::string redirect=query_value(url,"redirect_uri"),state=query_value(url,"state");int port=0;assert(sscanf(redirect.c_str(),"http://127.0.0.1:%d/auth/callback",&port)==1);
 int fd=socket(AF_INET,SOCK_STREAM,0);assert(fd>=0);sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_port=htons(port);addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);assert(!connect(fd,(sockaddr*)&addr,sizeof addr));std::string request="GET /auth/callback?state="+state+"&code=owned-code&client_id=oaiapp_owned HTTP/1.1\r\nHost: 127.0.0.1:"+std::to_string(port)+"\r\n\r\n";assert(send(fd,request.data(),request.size(),0)==(ssize_t)request.size());h.poll();char response[512];assert(recv(fd,response,sizeof response,0)>0);close(fd);assert(h.phase()=="failed"&&h.calls==1&&h.credentials()==0);h.advance(100000);h.poll();assert(h.calls==1);puts("PASS OpenAI one-shot authorization code exchange is never retried by device-poll policy");
}
int main(int argc,char **argv){timeout_success();if(argc>1&&!strcmp(argv[1],"--before"))return 0;retryable();terminal();slowdown();expiry();cancel_and_retain();vault_pause();invalid_token_storage();openai_no_replay();puts("PASS independent C++ POSIX account host; no Dunlin app, no user state or live HTTPS; actual component and injected host boundaries");}
