#define _POSIX_C_SOURCE 200809L
#include "dunlin/mcp_host.h"
#include "dunlin/compact/json.h"
#include <curl/curl.h>
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdint.h>
typedef struct json_object J;
#define MESSAGE_MAX 1048576
#define QUEUE_MAX 4194304
typedef struct queued {char *text;size_t size;struct queued *next;} queued;
typedef struct http_peer http_peer;
typedef struct transfer {
 http_peer *peer;CURL *easy;struct curl_slist *headers;char *body,*data,*line;
 size_t used,line_used,total;int sse,json,failed,complete,is_request,is_initialize,after_cr,seen_sse_line;
 int response_status,in_response_headers,seen_content_type;
 int64_t id;struct transfer *next;
} transfer;
struct http_peer {char *url,*session;char version[16];struct curl_slist *extra;CURLM *multi;transfer *active,*initializing;queued *head,*tail;size_t queued,message_limit,queue_limit;int loopback,failed,limit_failure,auth_failure,tls_verification_failure;};
static J *get(J *j,const char *key){J *v=NULL;if(json_object_is_type(j,json_type_object))json_object_object_get_ex(j,key,&v);return v;}
static const char *str(J *j,const char *key){J *v=get(j,key);return json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;}
static int safe(const char *s,size_t max){if(!s||!*s||strlen(s)>max)return 0;for(const unsigned char *p=(const unsigned char*)s;*p;p++)if(*p<32||*p==127)return 0;return 1;}
static int append_header(struct curl_slist **list,const char *s){struct curl_slist *next=curl_slist_append(*list,s);if(!next)return 0;*list=next;return 1;}
static int enqueue(transfer *t,const char *s,size_t n){
 http_peer *p=t->peer;if(!n)return 1;if(n>p->message_limit||n>p->queue_limit-p->queued){p->limit_failure=1;return 0;}if(memchr(s,0,n))return 0;
 J *j=dunlin_json_parse(s,n);if(!json_object_is_type(j,json_type_object)){json_object_put(j);return 0;}
 if(t->is_initialize&&get(j,"result")){
  const char *v=str(get(j,"result"),"protocolVersion");if(!v||strlen(v)>=sizeof p->version){json_object_put(j);return 0;}snprintf(p->version,sizeof p->version,"%s",v);
 }
 J *id=get(j,"id");if(t->is_request&&!get(j,"method")&&json_object_is_type(id,json_type_int)&&json_object_get_int64(id)==t->id)t->complete=1;
 json_object_put(j);queued *q=calloc(1,sizeof *q);if(!q)return 0;q->text=malloc(n);if(!q->text){free(q);return 0;}memcpy(q->text,s,n);q->size=n;if(p->tail)p->tail->next=q;else p->head=q;p->tail=q;p->queued+=n;return 1;
}
static int sse_line(transfer *t){
 const char *line=t->line;
 size_t n=t->line_used;
 if(!t->seen_sse_line){
  t->seen_sse_line=1;
  /* The first line may start with one UTF-8 byte order mark. */
  if(n>=3&&!memcmp(line,"\xef\xbb\xbf",3)){line+=3;n-=3;}
 }
 if(!n){if(t->used){if(t->data[t->used-1]=='\n')t->used--;if(!enqueue(t,t->data,t->used))return 0;t->used=0;}}
 else if(n>=5&&!memcmp(line,"data:",5)){size_t start=n>5&&line[5]==' '?6:5,len=n-start;if(len+1>t->peer->message_limit-t->used){t->peer->limit_failure=1;return 0;}memcpy(t->data+t->used,line+start,len);t->used+=len;t->data[t->used++]='\n';}
 /* Event id and retry are deliberately not used: disconnect never replays. */
 t->line_used=0;return 1;
}
static int sse_body(transfer *t,const char *data,size_t size){
 for(size_t i=0;i<size;i++){
  char byte=data[i];
  if(t->after_cr){
   t->after_cr=0;
   /* A CRLF pair can straddle two curl callbacks. */
   if(byte=='\n')continue;
  }
  if(byte=='\r'||byte=='\n'){
   if(!sse_line(t))return 0;
   t->after_cr=byte=='\r';
  }else{
   if(t->line_used==t->peer->message_limit){
    t->peer->limit_failure=1;
    return 0;
   }
   t->line[t->line_used++]=byte;
  }
 }
 return 1;
}
static size_t body(char *s,size_t count,size_t size,void *raw){
 transfer *t=raw;if(count&&size>SIZE_MAX/count)return 0;size_t n=count*size;
 if(n>t->peer->queue_limit-t->total){t->peer->limit_failure=1;t->failed=1;return 0;}t->total+=n;
 if(t->response_status<200||t->response_status>=300)return n;
 if(t->sse){if(!sse_body(t,s,n)){t->failed=1;return 0;}}
 else if(t->json){if(n>t->peer->message_limit-t->used){t->peer->limit_failure=1;t->failed=1;return 0;}memcpy(t->data+t->used,s,n);t->used+=n;}
 else{t->failed=1;return 0;}return n;
}
static int field_whitespace(char byte){
 return byte==' '||byte=='\t';
}
static int matches_media_type(const char *value,const char *end,const char *type){
 size_t length=strlen(type);
 if((size_t)(end-value)<length||strncasecmp(value,type,length))return 0;
 value+=length;
 while(value<end&&field_whitespace(*value))value++;
 if(value==end)return 1;
 if(*value++!=';')return 0;
 /* A proxy can combine repeated fields. Only quoted parameters may contain commas. */
 int quoted=0;
 while(value<end){
  char byte=*value++;
  if(quoted&&byte=='\\'){
   if(value==end)return 0;
   value++;
  }else if(byte=='"')quoted=!quoted;
  else if(byte==','&&!quoted)return 0;
 }
 return !quoted;
}
static size_t header(char *s,size_t count,size_t size,void *raw){
 transfer *t=raw;http_peer *p=t->peer;if(count&&size>SIZE_MAX/count)return 0;size_t n=count*size;if(n>8192){t->failed=1;return 0;}
 if(n>=5&&!memcmp(s,"HTTP/",5)){
  const char *code=memchr(s,' ',n);
  if(!code||s+n-code<4||code[1]<'0'||code[1]>'9'||
     code[2]<'0'||code[2]>'9'||code[3]<'0'||code[3]>'9'){t->failed=1;return 0;}
  t->response_status=(code[1]-'0')*100+(code[2]-'0')*10+code[3]-'0';
  t->in_response_headers=1;
  t->sse=t->json=t->seen_content_type=0;
  return n;
 }
 if((n==2&&s[0]=='\r'&&s[1]=='\n')||(n==1&&s[0]=='\n'))t->in_response_headers=0;
 /* Interim replies, HTTP errors and chunked trailers cannot set MCP state. */
 if(!t->in_response_headers||t->response_status<200||t->response_status>=300)return n;
 const char *end=s+n;
 while(end>s&&(end[-1]=='\r'||end[-1]=='\n'||field_whitespace(end[-1])))end--;
 if(n>13&&!strncasecmp(s,"Content-Type:",13)){
  if(t->seen_content_type){t->failed=1;return 0;}
  t->seen_content_type=1;
  const char *value=s+13;
  while(value<end&&field_whitespace(*value))value++;
  t->sse=matches_media_type(value,end,"text/event-stream");
  t->json=matches_media_type(value,end,"application/json");
 }
 if(n>15&&!strncasecmp(s,"Mcp-Session-Id:",15)){
  const char *begin=s+15;
  while(begin<end&&field_whitespace(*begin))begin++;
  size_t len=(size_t)(end-begin);if(!len||len>128||memchr(begin,0,len)){t->failed=1;return 0;}
  char value[129];memcpy(value,begin,len);value[len]=0;for(size_t i=0;i<len;i++)if((unsigned char)value[i]<33||(unsigned char)value[i]>126){t->failed=1;return 0;}
  if(p->session){if(strcmp(p->session,value)){t->failed=1;return 0;}}
  else if(!t->is_initialize){t->failed=1;return 0;}else if(!(p->session=strdup(value))){t->failed=1;return 0;}
 }
 return n;
}
static void free_transfer(transfer *t){curl_easy_cleanup(t->easy);curl_slist_free_all(t->headers);free(t->body);free(t->data);free(t->line);free(t);}
static void dispose(transfer *t){curl_multi_remove_handle(t->peer->multi,t->easy);free_transfer(t);}
static void remove_transfer(http_peer *p,transfer *t){transfer **slot=&p->active;while(*slot&&*slot!=t)slot=&(*slot)->next;if(*slot)*slot=t->next;if(p->initializing==t)p->initializing=NULL;dispose(t);}
static int await_initialization(http_peer *p,const dc_mcp_control *control);
static int send_message(void *raw,const char *s,size_t n,const dc_mcp_control *control){
 http_peer *p=raw;if(p->failed||!s||n>p->message_limit||memchr(s,0,n))return 0;
 size_t active=0;for(transfer *t=p->active;t;t=t->next)active++;if(active>=8)return 0;
 J *j=dunlin_json_parse(s,n);if(!j)return 0;transfer *t=calloc(1,sizeof *t);if(!t){json_object_put(j);return 0;}t->peer=p;t->body=malloc(n+1);t->data=malloc(p->message_limit+1);t->line=malloc(p->message_limit+1);t->easy=curl_easy_init();
 const char *method=str(j,"method");J *id=get(j,"id");t->is_request=method&&id;t->id=json_object_get_int64(id);t->is_initialize=method&&!strcmp(method,"initialize");
 int cancel_notice=method&&!id&&!strcmp(method,"notifications/cancelled");
 int initialized_notice=method&&!id&&!strcmp(method,"notifications/initialized");
 json_object_put(j);
 if(!t->body||!t->data||!t->line||!t->easy){if(t->easy)curl_easy_cleanup(t->easy);free(t->body);free(t->data);free(t->line);free(t);return 0;}memcpy(t->body,s,n);t->body[n]=0;
 int ok=append_header(&t->headers,"Content-Type: application/json")&&append_header(&t->headers,"Accept: application/json, text/event-stream");
 for(struct curl_slist *h=p->extra;ok&&h;h=h->next)ok=append_header(&t->headers,h->data);
 char h[192];if(ok&&p->session){snprintf(h,sizeof h,"Mcp-Session-Id: %s",p->session);ok=append_header(&t->headers,h);}
 if(ok&&p->version[0]&&!t->is_initialize){snprintf(h,sizeof h,"MCP-Protocol-Version: %s",p->version);ok=append_header(&t->headers,h);}
 uint64_t now=control&&control->now_ms?control->now_ms(control->user):0,left=control&&control->deadline_ms>now?control->deadline_ms-now:0;if(!left||left>3600000)ok=0;
#define SET(k,v) do{if(ok&&curl_easy_setopt(t->easy,k,v)!=CURLE_OK)ok=0;}while(0)
 if(p->loopback)SET(CURLOPT_PROXY,"");
 SET(CURLOPT_SUPPRESS_CONNECT_HEADERS,1L);
 SET(CURLOPT_URL,p->url);SET(CURLOPT_HTTPHEADER,t->headers);SET(CURLOPT_POST,1L);SET(CURLOPT_POSTFIELDS,t->body);SET(CURLOPT_POSTFIELDSIZE,(long)n);SET(CURLOPT_USERAGENT,"dunlin-mcp/0.3.1-dev");SET(CURLOPT_FOLLOWLOCATION,0L);SET(CURLOPT_SSL_VERIFYPEER,1L);SET(CURLOPT_SSL_VERIFYHOST,2L);SET(CURLOPT_PROTOCOLS_STR,"http,https");SET(CURLOPT_NOSIGNAL,1L);SET(CURLOPT_CONNECTTIMEOUT_MS,5000L);SET(CURLOPT_TIMEOUT_MS,(long)left);SET(CURLOPT_WRITEFUNCTION,body);SET(CURLOPT_WRITEDATA,t);SET(CURLOPT_HEADERFUNCTION,header);SET(CURLOPT_HEADERDATA,t);SET(CURLOPT_PRIVATE,t);
#undef SET
 if(!ok){free_transfer(t);return 0;}
 /* The client closes immediately after this notice. Finish only this POST
  * within the supplied cleanup deadline, without driving the old request. */
 if(cancel_notice){
  long status=0;CURLcode code=curl_easy_perform(t->easy);
  curl_easy_getinfo(t->easy,CURLINFO_RESPONSE_CODE,&status);
  ok=code==CURLE_OK&&status==202&&!t->total;
  free_transfer(t);return ok;
 }
 if(curl_multi_add_handle(p->multi,t->easy)!=CURLM_OK){free_transfer(t);return 0;}
 t->next=p->active;p->active=t;
 if(!initialized_notice)return 1;
 /* The next message uses a separate POST and could otherwise overtake
  * this notification. Wait for its empty 202 before reporting readiness. */
 p->initializing=t;
 return await_initialization(p,control);
}
static int pump(http_peer *p){
 int running=0;if(curl_multi_perform(p->multi,&running)!=CURLM_OK)return 0;
 int left=0;CURLMsg *msg;while((msg=curl_multi_info_read(p->multi,&left))){
  if(msg->msg!=CURLMSG_DONE)continue;transfer *t=NULL;curl_easy_getinfo(msg->easy_handle,CURLINFO_PRIVATE,&t);if(!t)return 0;long status=0;curl_easy_getinfo(t->easy,CURLINFO_RESPONSE_CODE,&status);
  if(status==401||status==403)p->auth_failure=1;
  if(msg->data.result==CURLE_PEER_FAILED_VERIFICATION)p->tls_verification_failure=1;
  int ok=msg->data.result==CURLE_OK&&!t->failed&&status>=200&&status<300;
  if(ok&&t->is_request&&t->json)ok=enqueue(t,t->data,t->used);
  if(ok&&t->is_request)ok=t->complete;
  if(ok&&!t->is_request)ok=status==202&&t->total==0;
  remove_transfer(p,t);if(!ok)return 0;
 }
 /* A complete SSE RPC does not need to keep its POST connection alive. */
 transfer *t=p->active;while(t){transfer *next=t->next;if(t->failed)return 0;if(t->is_request&&t->sse&&t->complete){long status=0;curl_easy_getinfo(t->easy,CURLINFO_RESPONSE_CODE,&status);if(status<200||status>=300)return 0;remove_transfer(p,t);}t=next;}
 return 1;
}
static int await_initialization(http_peer *p,const dc_mcp_control *control){
 while(p->initializing){
  if((control->cancelled&&control->cancelled(control->user))||
     control->now_ms(control->user)>=control->deadline_ms||!pump(p))break;
  if(!p->initializing)return 1;
  if(curl_multi_poll(p->multi,NULL,0,20,NULL)!=CURLM_OK)break;
 }
 p->failed=1;
 return 0;
}
static int receive_error(const http_peer *p){
 return p->tls_verification_failure?-5:p->auth_failure?-4:p->limit_failure?-3:0;
}
static int receive_message(void *raw,char *out,size_t capacity,size_t *size,const dc_mcp_control *c){
 http_peer *p=raw;*size=0;for(;;){
  if(p->failed)return receive_error(p);if(c->cancelled&&c->cancelled(c->user))return -2;if(c->now_ms(c->user)>=c->deadline_ms)return -1;
  if(!pump(p)){p->failed=1;return receive_error(p);}
  if(p->head){queued *q=p->head;if(q->size>capacity)return -3;memcpy(out,q->text,q->size);*size=q->size;p->head=q->next;if(!p->head)p->tail=NULL;p->queued-=q->size;free(q->text);free(q);return 1;}
  if(!p->active)return 0;int fds=0;if(curl_multi_poll(p->multi,NULL,0,20,&fds)!=CURLM_OK){p->failed=1;return 0;}
 }
}
static void close_http(void *raw){http_peer *p=raw;while(p->active)remove_transfer(p,p->active);while(p->head){queued *q=p->head;p->head=q->next;free(q->text);free(q);}curl_multi_cleanup(p->multi);curl_slist_free_all(p->extra);free(p->url);free(p->session);free(p);}
int dc_mcp_http_io_limits(const char *url,const char *const *headers,size_t message_limit,size_t queue_limit,dc_mcp_io *out){
 if(out)*out=(dc_mcp_io){0};if(!out||message_limit<256||message_limit>4194304||queue_limit<message_limit||queue_limit>16777216||!safe(url,8192))return 0;CURLU *u=curl_url();char *scheme=NULL,*host=NULL,*part=NULL;int ok=u&&curl_url_set(u,CURLUPART_URL,url,0)==CURLUE_OK&&curl_url_get(u,CURLUPART_SCHEME,&scheme,0)==CURLUE_OK&&curl_url_get(u,CURLUPART_HOST,&host,0)==CURLUE_OK;
 int loopback=ok&&(!strcmp(host,"127.0.0.1")||!strcmp(host,"[::1]"));
 if(ok)ok=!strcmp(scheme,"https")||(!strcmp(scheme,"http")&&loopback);
 CURLUPart forbidden[]={CURLUPART_USER,CURLUPART_PASSWORD,CURLUPART_FRAGMENT,CURLUPART_QUERY};for(size_t i=0;ok&&i<sizeof forbidden/sizeof *forbidden;i++)if(curl_url_get(u,forbidden[i],&part,0)==CURLUE_OK){ok=0;curl_free(part);part=NULL;}
 curl_free(scheme);curl_free(host);curl_url_cleanup(u);if(!ok)return 0;
 http_peer *p=calloc(1,sizeof *p);if(!p)return 0;p->loopback=loopback;p->message_limit=message_limit;p->queue_limit=queue_limit;p->url=strdup(url);p->multi=curl_multi_init();if(!p->url||!p->multi){if(p->multi)curl_multi_cleanup(p->multi);free(p->url);free(p);return 0;}
 size_t bytes=0;if(headers)for(size_t i=0;headers[i];i++){
  const char *h=headers[i],*colon=strchr(h,':');size_t name=colon?(size_t)(colon-h):0;if(i>=32||!safe(h,8192)||!name||strspn(h,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-")!=name||bytes>32768-strlen(h)){close_http(p);return 0;}
  const char *reserved[]={"Host","Content-Type","Content-Length","Accept","Mcp-Session-Id","MCP-Protocol-Version","Transfer-Encoding","Connection","Expect"};for(size_t j=0;j<sizeof reserved/sizeof *reserved;j++)if(strlen(reserved[j])==name&&!strncasecmp(h,reserved[j],name)){close_http(p);return 0;}
  bytes+=strlen(h);if(!append_header(&p->extra,h)){close_http(p);return 0;}
 }
 *out=(dc_mcp_io){p,send_message,receive_message,close_http};return 1;
}
int dc_mcp_http_io(const char *url,const char *const *headers,dc_mcp_io *out){return dc_mcp_http_io_limits(url,headers,MESSAGE_MAX,QUEUE_MAX,out);}
