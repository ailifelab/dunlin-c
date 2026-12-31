#define _XOPEN_SOURCE 700
#include "../../desktop/extensions.h"
#include "../../desktop/catalog.h"
#include "../../desktop/skills.h"
#include "../../desktop/package_store.h"
#include "dunlin/compact/json.h"
#include "dunlin/compact/agent.h"
#include "dunlin/catalog_plan.h"
#include "dunlin/content_hash.h"
#include "dunlin/extension_services.h"
#include <openssl/evp.h>
#include <curl/curl.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <dirent.h>
#include <stdint.h>
#include <strings.h>
typedef struct json_object J;
#include "../json_fields.h"
static int text(const char *s,size_t n){return s&&*s&&strlen(s)<=n&&ah_utf8_text(s,strlen(s));}
static int ident(const char *s){return text(s,128)&&strspn(s,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-:/@+")==strlen(s);}
static int hex(const char *s,size_t n){return s&&strlen(s)==n&&strspn(s,"0123456789abcdef")==n;}
static int unhex(const char *s,unsigned char *p,size_t n){if(!hex(s,n*2))return 0;for(size_t i=0;i<n;i++){char b[3]={s[i*2],s[i*2+1],0};p[i]=(unsigned char)strtoul(b,NULL,16);}return 1;}
static sqlite3_stmt *prep(dc_store *s,const char *v){sqlite3_stmt *q=NULL;return sqlite3_prepare_v2(s->db,v,-1,&q,NULL)==SQLITE_OK?q:NULL;}
static void db_bind(sqlite3_stmt *q,int i,const char *v){sqlite3_bind_text(q,i,v?v:"",-1,SQLITE_TRANSIENT);}
static int step(sqlite3_stmt *q){int ok=q&&sqlite3_step(q)==SQLITE_DONE;sqlite3_finalize(q);return ok;}
static int sql(dc_store *s,const char *v){return sqlite3_exec(s->db,v,NULL,NULL,NULL)==SQLITE_OK;}
static J *reply(int ok,const char *error,J *data){J *r=json_object_new_object();json_object_object_add(r,"ok",json_object_new_boolean(ok));if(error)json_object_object_add(r,"error",json_object_new_string(error));if(data)json_object_object_add(r,"data",data);return r;}
static J *fail(const char *e){return reply(0,e,NULL);}
static int https(const char *url){
 if(!url||strlen(url)>2048||strncmp(url,"https://",8)||strpbrk(url,"\r\n"))return 0;
 CURLU *u=curl_url();if(!u)return 0;char *host=NULL,*user=NULL,*password=NULL,*fragment=NULL;
 int ok=curl_url_set(u,CURLUPART_URL,url,0)==CURLUE_OK&&curl_url_get(u,CURLUPART_HOST,&host,0)==CURLUE_OK&&host&&*host;
 if(curl_url_get(u,CURLUPART_USER,&user,0)==CURLUE_OK||curl_url_get(u,CURLUPART_PASSWORD,&password,0)==CURLUE_OK||curl_url_get(u,CURLUPART_FRAGMENT,&fragment,0)==CURLUE_OK)ok=0;
 curl_free(host);curl_free(user);curl_free(password);curl_free(fragment);curl_url_cleanup(u);return ok;
}
#include "source_config.h"
static void recover_catalog_batches(dc_store *);
int dc_catalog_schema(dc_store *s){int ok=sql(s,
 "CREATE TABLE IF NOT EXISTS community_indexes(url TEXT PRIMARY KEY,payload TEXT NOT NULL,updated INTEGER NOT NULL);"
 "CREATE TABLE IF NOT EXISTS catalog_sources(id TEXT PRIMARY KEY,url TEXT NOT NULL UNIQUE,title TEXT NOT NULL,public_key TEXT NOT NULL,catalog_id TEXT NOT NULL DEFAULT '',revision INTEGER NOT NULL DEFAULT -1,payload TEXT,etag TEXT NOT NULL DEFAULT '',verified_at INTEGER NOT NULL DEFAULT 0,error TEXT NOT NULL DEFAULT '',enabled INTEGER NOT NULL DEFAULT 1);"
 "CREATE TABLE IF NOT EXISTS catalog_page_snapshots(source TEXT PRIMARY KEY,digest TEXT NOT NULL);"
 "CREATE TABLE IF NOT EXISTS catalog_versions(source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,digest TEXT NOT NULL,manifest_digest TEXT NOT NULL,kind TEXT NOT NULL,PRIMARY KEY(source,package,version));"
 "CREATE TABLE IF NOT EXISTS catalog_packages(source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,digest TEXT NOT NULL,kind TEXT NOT NULL,manifest TEXT NOT NULL,path TEXT NOT NULL,installed INTEGER NOT NULL DEFAULT(unixepoch()),PRIMARY KEY(source,package,version));"
 "CREATE TABLE IF NOT EXISTS catalog_engine_withdrawals(source TEXT NOT NULL,package TEXT NOT NULL,version TEXT NOT NULL,PRIMARY KEY(source,package,version));"
 "CREATE INDEX IF NOT EXISTS catalog_package_paths ON catalog_packages(path);");
 if(ok)recover_catalog_batches(s);
 return ok;
}
static const char *compatibility(dc_store *,J *,const char *);
static int engine_release_withdrawn(dc_store *,const char *,const char *,const char *);
/* 目录只投影兼容性。独立读者没有运行实例，纯数据主题与原生宿主的静态规则一致。
 * 只有平台、架构、ABI 和依赖检查全部满足才会走到此处。安装仍由写者重新执行完整检查。 */
static const char *listed_compatibility(dc_store *s,J *version,const char *kind){
 const char *reason=compatibility(s,version,kind);
 if(eq(reason,"extension_state_unavailable")&&eq(kind,"theme")&&
    eq(str(get(version,"engines"),"host"),"native-theme")&&s->lock==-1&&sqlite3_db_readonly(s->db,"main")==1)
  return NULL;
 return reason;
}
/* 两条路径共用同一份兼容性、撤回、过期和已安装状态投影。接管并释放查询。 */
static J *source_rows(dc_store *s,sqlite3_stmt *q){
 if(!q)return fail("storage_error");J *a=json_object_new_array();int rc;
 const char *keys[]={"id","url","title","publicKey","catalogID","revision","verifiedAt","error","enabled"};
 while((rc=sqlite3_step(q))==SQLITE_ROW){
  if(sqlite3_column_int(q,10)){
   sqlite3_finalize(q);json_object_put(a);return fail("source_identity_changed");
  }
  J *o=json_object_new_object();for(int i=0;i<9;i++)json_object_object_add(o,keys[i],i==5||i==6?json_object_new_int64(sqlite3_column_int64(q,i)):i==8?json_object_new_boolean(sqlite3_column_int(q,i)):json_object_new_string((const char*)sqlite3_column_text(q,i)));const char *raw=(const char*)sqlite3_column_text(q,9);J *p=raw?dunlin_json_parse(raw,strlen(raw)):NULL;json_object_object_add(o,"expiresAt",json_object_new_int64(json_object_get_int64(get(p,"expiresAt"))));J *entries=get(p,"entries");for(size_t j=0;entries&&j<json_object_array_length(entries);j++){J *e=json_object_array_get_idx(entries,j),*versions=get(e,"versions");for(size_t k=0;versions&&k<json_object_array_length(versions);k++){J *v=json_object_array_get_idx(versions,k);const char *reason=listed_compatibility(s,v,str(e,"kind"));if(!sqlite3_column_int(q,8))reason="source_disabled";if(json_object_get_int64(get(p,"expiresAt"))<=(int64_t)time(NULL))reason="catalog_expired";J *ws=get(p,"withdrawals");for(size_t w=0;ws&&w<json_object_array_length(ws);w++){J *item=json_object_array_get_idx(ws,w);if(eq(str(item,"packageId"),str(e,"packageId"))&&eq(str(item,"version"),str(v,"version")))reason="version_withdrawn";}if(eq(str(e,"kind"),"engine-assets")&&engine_release_withdrawn(s,(const char*)sqlite3_column_text(q,0),str(e,"packageId"),str(v,"version")))reason="version_withdrawn";json_object_object_add(v,"installable",json_object_new_boolean(!reason));json_object_object_add(v,"reason",json_object_new_string(reason?reason:""));sqlite3_stmt *installed=prep(s,"SELECT 1 FROM catalog_packages WHERE source=? AND package=? AND version=?");if(installed){db_bind(installed,1,(const char*)sqlite3_column_text(q,0));db_bind(installed,2,str(e,"packageId"));db_bind(installed,3,str(v,"version"));}int found=installed&&sqlite3_step(installed)==SQLITE_ROW;sqlite3_finalize(installed);json_object_object_add(v,"installed",json_object_new_boolean(found));}}
 json_object_object_add(o,"entries",get(p,"entries")?json_object_get(get(p,"entries")):json_object_new_array());json_object_put(p);json_object_array_add(a,o);}
 sqlite3_finalize(q);if(rc!=SQLITE_DONE){json_object_put(a);return fail("storage_error");}return reply(1,NULL,a);
}
static J *sources(dc_store *s){
 return source_rows(s,prep(s,"SELECT id,url,title,public_key,catalog_id,revision,verified_at,error,enabled,payload,0 "
                            "FROM catalog_sources ORDER BY title,id"));
}
static J *source_config_view(dc_store *s){
 J *root=NULL;
 const char *error=source_config_read(s,&root);
 if(error)return fail(error);
 if(!root){
  /* 与首次初始化使用同一合法性检查，但不发布文件。 */
  root=source_config_snapshot(s);
  if(!root)return fail("source_config_invalid");
  json_object_put(root);
  return sources(s);
 }
 /* 配置文件决定名称和启用状态。只在原标识、地址和公钥均匹配时沿用缓存。
  * 与写者同步规则相同，文件中删掉的旧来源仍展示为停用，新来源尚无签名版本。 */
 sqlite3_stmt *q=prep(s,
  "WITH cfg(id,url,title,pk,enabled) AS ("
  "SELECT json_extract(value,'$.id'),json_extract(value,'$.url'),json_extract(value,'$.title'),"
  "json_extract(value,'$.publicKey'),json_extract(value,'$.enabled') FROM json_each(?1,'$.sources')) "
  "SELECT c.id,c.url,c.title,c.pk,coalesce(d.catalog_id,''),coalesce(d.revision,-1),"
  "coalesce(d.verified_at,0),coalesce(d.error,''),c.enabled,d.payload,"
  "d.id IS NOT NULL AND (d.id<>c.id OR d.url<>c.url OR d.public_key<>c.pk) "
  "FROM cfg c LEFT JOIN catalog_sources d ON d.id=c.id OR d.url=c.url "
  "UNION ALL SELECT id,url,title,public_key,catalog_id,revision,verified_at,error,0,payload,0 "
  "FROM catalog_sources d WHERE NOT EXISTS(SELECT 1 FROM cfg WHERE cfg.id=d.id) ORDER BY 3,1");
 const char *raw=json_object_to_json_string_ext(root,JSON_C_TO_STRING_PLAIN);
 if(!q||!raw||sqlite3_bind_text(q,1,raw,-1,SQLITE_TRANSIENT)!=SQLITE_OK){
  sqlite3_finalize(q);json_object_put(root);return fail("storage_error");
 }
 json_object_put(root);
 return source_rows(s,q);
}
static char *base64(J *object,const char *key,size_t max,size_t *n){
 const char *b=str(object,key);if(!b)return NULL;size_t length=strlen(b);if(!length||length%4||length>max*4/3+8||strspn(b,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=")!=length)return NULL;
 size_t padding=b[length-1]=='='?(b[length-2]=='='?2:1):0;if(memchr(b,'=',length-padding))return NULL;
 unsigned char *out=malloc(length/4*3+1);if(!out)return NULL;int decoded=EVP_DecodeBlock(out,(const unsigned char*)b,(int)length);if(decoded<0||(size_t)decoded<padding||(size_t)decoded-padding>max){free(out);return NULL;}*n=(size_t)decoded-padding;out[*n]=0;return (char*)out;
}
static int verify(const char *public_key,const char *sig,const char *payload,size_t n){
 unsigned char key[32],signature[64];if(!unhex(public_key,key,32)||!unhex(sig,signature,64))return 0;EVP_PKEY *p=EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519,NULL,key,32);EVP_MD_CTX *ctx=EVP_MD_CTX_new();int ok=p&&ctx&&EVP_DigestVerifyInit(ctx,NULL,NULL,NULL,p)==1&&EVP_DigestVerify(ctx,signature,64,(const unsigned char*)payload,n)==1;EVP_MD_CTX_free(ctx);EVP_PKEY_free(p);return ok;
}
static int list(J *p,const char *key,size_t max){J *a=get(p,key);return json_object_is_type(a,json_type_array)&&json_object_array_length(a)<=max;}
static int valid_manifest_ref(J *v,const char *kind){
 const char *format=eq(kind,"engine-assets")?"dunlin.engine-files.v1":"dunlin.files.v1";
 J *src=get(v,"artifactSource");return text(str(v,"version"),128)&&hex(str(v,"digest"),64)&&hex(str(v,"manifestDigest"),64)&&eq(str(src,"type"),"https_immutable_archive")&&eq(str(src,"format"),format)&&https(str(src,"url"))&&list(v,"platforms",8)&&list(v,"architectures",8)&&list(v,"dependencies",128)&&list(v,"capabilities",128)&&json_object_is_type(get(v,"engines"),json_type_object);
}
enum { CATALOG_PAGE_LIMIT=16, CATALOG_TRANSFER_BYTES=4194304, CATALOG_PAGE_BYTES=2097152 };
static int cursor_valid(const char *cursor){
 return text(cursor,128)&&strspn(cursor,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==strlen(cursor);
}
static int cursor_field(J *page,const char *key){
 J *v=get(page,key);
 const char *cursor=str(page,key);
 return !v||(cursor&&(!*cursor||cursor_valid(cursor)));
}
static int catalog_number(J *page,const char *key){
 J *value=get(page,key);
 return json_object_is_type(value,json_type_int)&&json_object_get_int64(value)>=0&&json_object_get_uint64(value)<=INT64_MAX;
}
static int valid_page(J *p){
 int64_t now=(int64_t)time(NULL),issued=json_object_get_int64(get(p,"issuedAt")),expires=json_object_get_int64(get(p,"expiresAt"));
 if(!catalog_number(p,"issuedAt")||!catalog_number(p,"expiresAt")||!catalog_number(p,"revision")||
    !eq(str(p,"protocol"),"dunlin.catalog")||!json_object_is_type(get(p,"major"),json_type_int)||
    json_object_get_int(get(p,"major"))!=1||!ident(str(p,"catalogId"))||!text(str(p,"title"),256)||
    !text(str(p,"publisher"),256)||!ident(str(p,"keyId"))||issued<=0||issued>now+300||
    expires<=now||expires<=issued||!list(p,"entries",500)||!list(p,"withdrawals",500))return 0;
 if(!cursor_field(p,"cursor")||!cursor_field(p,"nextPage"))return 0;
 J *entries=get(p,"entries");for(size_t i=0;i<json_object_array_length(entries);i++){
  J *e=json_object_array_get_idx(entries,i);const char *kind=str(e,"kind");if(!ident(str(e,"packageId"))||(!eq(kind,"skill")&&!eq(kind,"plugin")&&!eq(kind,"theme")&&!eq(kind,"engine-assets"))||!text(str(e,"displayName"),256)||!text(str(e,"publisher"),256)||!text(str(e,"license"),256)||!list(e,"versions",50))return 0;
  for(size_t j=0;j<i;j++)if(eq(str(e,"packageId"),str(json_object_array_get_idx(entries,j),"packageId")))return 0;
  J *versions=get(e,"versions");for(size_t j=0;j<json_object_array_length(versions);j++){J *v=json_object_array_get_idx(versions,j);if(!valid_manifest_ref(v,kind))return 0;for(size_t k=0;k<j;k++)if(eq(str(v,"version"),str(json_object_array_get_idx(versions,k),"version")))return 0;}
 }
 J *withdrawals=get(p,"withdrawals");for(size_t i=0;i<json_object_array_length(withdrawals);i++){J *w=json_object_array_get_idx(withdrawals,i);if(!ident(str(w,"packageId"))||!text(str(w,"version"),128)||!text(str(w,"reason"),2048))return 0;}
 return 1;
}
static int empty_cursor(J *p,const char *field){
 const char *value=str(p,field);
 return !value||!*value;
}
static int valid_payload(J *p){
 return valid_page(p)&&empty_cursor(p,"cursor")&&empty_cursor(p,"nextPage");
}
static void catalog_error(dc_store *s,const char *id,const char *error){
 sqlite3_stmt *q=prep(s,"UPDATE catalog_sources SET error=? WHERE id=? AND enabled=1");
 if(q){db_bind(q,1,error);db_bind(q,2,id);}
 step(q);
}

static J *signed_page(const char *key,const char *raw,size_t length,char **plain,char digest[65],const char **error){
 *error="invalid_signature_or_envelope";
 J *envelope=raw&&length<=CATALOG_TRANSFER_BYTES?dunlin_json_parse(raw,length):NULL;
 size_t n=0;
 char *payload=eq(str(envelope,"algorithm"),"Ed25519")?base64(envelope,"payload",CATALOG_PAGE_BYTES,&n):NULL;
 int signed_ok=payload&&verify(key,str(envelope,"signature"),payload,n);
 json_object_put(envelope);
 if(!signed_ok){free(payload);return NULL;}
 *error="invalid_or_expired_catalog";
 J *page=strlen(payload)==n?dunlin_json_parse(payload,n):NULL;
 if(!valid_page(page)){json_object_put(page);free(payload);return NULL;}
 if(digest)dc_sha256(payload,n,digest);
 if(plain)*plain=payload;
 else free(payload);
 return page;
}

static int unchanged_versions(J *old_entries,J *new_entries){
 for(size_t a=0;old_entries&&a<json_object_array_length(old_entries);a++){
  J *old=json_object_array_get_idx(old_entries,a);
  for(size_t b=0;b<json_object_array_length(new_entries);b++){
   J *next=json_object_array_get_idx(new_entries,b);
   if(!eq(str(old,"packageId"),str(next,"packageId")))continue;
   if(!eq(str(old,"kind"),str(next,"kind")))return 0;
   J *prior_versions=get(old,"versions"),*new_versions=get(next,"versions");
   for(size_t c=0;c<json_object_array_length(prior_versions);c++){
    J *x=json_object_array_get_idx(prior_versions,c);
    for(size_t d=0;d<json_object_array_length(new_versions);d++){
     J *y=json_object_array_get_idx(new_versions,d);
     if(eq(str(x,"version"),str(y,"version"))&&
        (!eq(str(x,"digest"),str(y,"digest"))||!eq(str(x,"manifestDigest"),str(y,"manifestDigest"))))return 0;
    }
   }
  }
 }
 return 1;
}

static const char *save_versions(dc_store *s,const char *id,J *entries){
 for(size_t a=0;a<json_object_array_length(entries);a++){
  J *e=json_object_array_get_idx(entries,a),*versions=get(e,"versions");
  for(size_t b=0;b<json_object_array_length(versions);b++){
   J *v=json_object_array_get_idx(versions,b);
   sqlite3_stmt *q=prep(s,"INSERT INTO catalog_versions VALUES(?,?,?,?,?,?) ON CONFLICT(source,package,version)"
      " DO UPDATE SET digest=excluded.digest WHERE catalog_versions.digest=excluded.digest"
      " AND catalog_versions.manifest_digest=excluded.manifest_digest AND catalog_versions.kind=excluded.kind");
   if(q){
    db_bind(q,1,id);db_bind(q,2,str(e,"packageId"));db_bind(q,3,str(v,"version"));
    db_bind(q,4,str(v,"digest"));db_bind(q,5,str(v,"manifestDigest"));db_bind(q,6,str(e,"kind"));
   }
   if(!step(q))return "storage_error";
   if(sqlite3_changes(s->db)!=1)return "immutable_catalog_version_changed";
  }
 }
 return NULL;
}

static int save_withdrawals(dc_store *s,const char *id,J *withdrawals){
 char source[160];
 snprintf(source,sizeof source,"catalog:%s",id);
 const char *commands[]={
   "UPDATE skill_versions SET quarantined=1 WHERE source=? AND package=? AND version=?",
   "UPDATE extension_versions SET quarantined=1,error='catalog_withdrawal' WHERE source=? AND package=? AND version=?"
 };
 for(size_t w=0;w<json_object_array_length(withdrawals);w++){
  J *item=json_object_array_get_idx(withdrawals,w);
  sqlite3_stmt *withdraw=prep(s,"INSERT OR IGNORE INTO catalog_engine_withdrawals VALUES(?,?,?)");
  if(withdraw){db_bind(withdraw,1,id);db_bind(withdraw,2,str(item,"packageId"));db_bind(withdraw,3,str(item,"version"));}
  if(!step(withdraw))return 0;
  for(size_t i=0;i<sizeof commands/sizeof *commands;i++){
   sqlite3_stmt *q=prep(s,commands[i]);
   if(q){db_bind(q,1,source);db_bind(q,2,str(item,"packageId"));db_bind(q,3,str(item,"version"));}
   if(!step(q))return 0;
  }
 }
 return 1;
}

static J *commit_catalog(dc_store *s,const char *id,const char *key,const char *url,
                         J *page,const char *payload,const char *snapshot,const char *etag){
 const char *error="storage_error";
 if(!sql(s,"BEGIN IMMEDIATE"))return fail(error);
 sqlite3_stmt *q=prep(s,"SELECT s.catalog_id,s.revision,s.payload,COALESCE(p.digest,'')"
    " FROM catalog_sources s LEFT JOIN catalog_page_snapshots p ON p.source=s.id"
    " WHERE s.id=? AND s.enabled=1 AND s.public_key=? AND (?3='' OR s.url=?3)");
 if(q){db_bind(q,1,id);db_bind(q,2,key);db_bind(q,3,url);}
 J *old=NULL;
 int64_t revision=json_object_get_int64(get(page,"revision"));
 if(q&&sqlite3_step(q)==SQLITE_ROW){
  const char *catalog=(const char*)sqlite3_column_text(q,0),*previous=(const char*)sqlite3_column_text(q,2),
             *old_digest=(const char*)sqlite3_column_text(q,3);
  int64_t prior=sqlite3_column_int64(q,1);
  error=NULL;
  if(*catalog&&!eq(catalog,str(page,"catalogId")))error="catalog_identity_changed";
  else if(revision<prior||(revision==prior&&(!eq(previous,payload)||!eq(old_digest,snapshot))))
   error="catalog_revision_rollback_or_conflict";
  if(!error&&previous)old=dunlin_json_parse(previous,strlen(previous));
 }else if(q)error="source_missing_or_disabled";
 sqlite3_finalize(q);
 J *entries=get(page,"entries");
 if(!error&&!unchanged_versions(get(old,"entries"),entries))error="immutable_catalog_version_changed";
 json_object_put(old);
 if(!error){
  q=prep(s,"UPDATE catalog_sources SET catalog_id=?,revision=?,payload=?,etag=?,verified_at=unixepoch(),error='' WHERE id=?");
  if(q){
   db_bind(q,1,str(page,"catalogId"));sqlite3_bind_int64(q,2,revision);db_bind(q,3,payload);
   db_bind(q,4,etag);db_bind(q,5,id);
  }
  if(!step(q)||sqlite3_changes(s->db)!=1)error="storage_error";
 }
 if(!error){
  q=prep(s,*snapshot?"INSERT INTO catalog_page_snapshots VALUES(?,?) ON CONFLICT(source) DO UPDATE SET digest=excluded.digest":
          "DELETE FROM catalog_page_snapshots WHERE source=?");
  if(q){db_bind(q,1,id);if(*snapshot)db_bind(q,2,snapshot);}
  if(!step(q))error="storage_error";
 }
 if(!error)error=save_versions(s,id,entries);
 if(!error&&!save_withdrawals(s,id,get(page,"withdrawals")))error="storage_error";
 if(!error&&!sql(s,"COMMIT"))error="storage_error";
 if(error){sql(s,"ROLLBACK");catalog_error(s,id,error);return fail(error);}
 dc_extensions_enforce(s,NULL);
 return sources(s);
}

static J *accept_catalog(dc_store *s,const char *id,const char *raw){
 sqlite3_stmt *q=prep(s,"SELECT public_key FROM catalog_sources WHERE id=? AND enabled=1");
 if(q)db_bind(q,1,id);
 char *key=q&&sqlite3_step(q)==SQLITE_ROW?strdup((const char*)sqlite3_column_text(q,0)):NULL;
 sqlite3_finalize(q);
 if(!key)return fail("source_missing_or_disabled");
 const char *error=NULL;
 char *payload=NULL;
 J *page=signed_page(key,raw,raw?strlen(raw):0,&payload,NULL,&error),*result;
 if(page&&empty_cursor(page,"cursor")&&empty_cursor(page,"nextPage"))
  result=commit_catalog(s,id,key,NULL,page,payload,"","");
 else{catalog_error(s,id,error);result=fail(error);}
 free(key);free(payload);json_object_put(page);
 return result;
}
typedef struct catalog_range_response {
 const char *if_range;
 size_t offset;
 CURLcode result;
 char etag[256],content_range[96],length[32];
 int invalid;
 CURL *curl;
 long status;
 unsigned fields_seen;
 int fields_open;
 void (*checkpoint)(void *,const struct catalog_range_response *,const char *,size_t);
 void *stream;
} catalog_range_response;
typedef struct {char *bytes;FILE *file;size_t used,limit;long archive_timeout_ms,catalog_timeout_ms;char etag[256];const dc_hooks *hooks;catalog_range_response *range;} transfer;
static size_t receive(char *p,size_t size,size_t count,void *ctx){
 transfer *t=ctx;
 if(size&&count>SIZE_MAX/size)return 0;
 size_t n=size*count;
 if(n>t->limit-t->used)return 0;
 if(t->file){
  if(fwrite(p,1,n,t->file)!=n)return 0;
 }else{
  char *next=realloc(t->bytes,t->used+n+1);
  if(!next)return 0;
  t->bytes=next;memcpy(next+t->used,p,n);next[t->used+n]=0;
 }
 t->used+=n;
 return n;
}
static size_t receive_header(char *p,size_t size,size_t count,void *ctx){transfer *t=ctx;if(size&&count>SIZE_MAX/size)return 0;size_t n=size*count;if(n>6&&!strncasecmp(p,"etag: ",6)){size_t k=n-6;while(k&&(p[6+k-1]=='\r'||p[6+k-1]=='\n'))k--;if(k<sizeof t->etag&&!memchr(p+6,0,k)){memcpy(t->etag,p+6,k);t->etag[k]=0;}}return n;}
static int progress(void *ctx,curl_off_t a,curl_off_t b,curl_off_t c,curl_off_t d){(void)a;(void)b;(void)c;(void)d;transfer *t=ctx;return t->hooks&&t->hooks->cancelled?t->hooks->cancelled(t->hooks->user):0;}
/* Capture only the current response block. The first body callback needs
 * these fields before publishing a checkpoint, including on older libcurl.
 * A proxy CONNECT response, interim headers and trailers cannot supply them. */
static size_t receive_range_header(char *line,size_t size,size_t count,void *ctx){
 catalog_range_response *r=((transfer *)ctx)->range;
 if(size&&count>SIZE_MAX/size)return 0;
 size_t bytes=size*count,n=bytes;
 while(n&&(line[n-1]=='\r'||line[n-1]=='\n'))--n;
 if(n>=5&&!memcmp(line,"HTTP/",5)){
  r->etag[0]=r->content_range[0]=r->length[0]=0;
  r->fields_open=1;
  r->invalid=r->fields_seen=0;
  return bytes;
 }
 if(!r->fields_open)return bytes;
 if(!n){r->fields_open=0;return bytes;}
 if(line[0]==' '||line[0]=='\t'||memchr(line,0,n)){r->invalid=1;return bytes;}
 const char *colon=memchr(line,':',n);
 if(!colon)return bytes;
 size_t key=(size_t)(colon-line),start=key+1;
 while(start<n&&(line[start]==' '||line[start]=='\t'))++start;
 while(n>start&&(line[n-1]==' '||line[n-1]=='\t'))--n;
 const struct {const char *name;char *out;size_t cap;} fields[]={
  {"ETag",r->etag,sizeof r->etag},
  {"Content-Range",r->content_range,sizeof r->content_range},
  {"Content-Length",r->length,sizeof r->length},
  {"Content-Encoding",NULL,0}
 };
 for(unsigned i=0;i<sizeof fields/sizeof fields[0];++i){
  if(key!=strlen(fields[i].name)||strncasecmp(line,fields[i].name,key))continue;
  size_t len=n-start;
  if(r->fields_seen&(1u<<i))r->invalid=1;
  else if(!fields[i].out){
   if(len&&(len!=8||strncasecmp(line+start,"identity",8)))r->invalid=1;
  }else if(len>=fields[i].cap)r->invalid=1;
  else{
   memcpy(fields[i].out,line+start,len);
   fields[i].out[len]=0;
  }
  r->fields_seen|=1u<<i;
  break;
 }
 return bytes;
}
static size_t receive_catalog_range(char *bytes,size_t size,size_t count,void *ctx){
 transfer *download=ctx;
 catalog_range_response *response=download->range;
 size_t used=receive(bytes,size,count,ctx);
 if(!used)return 0;
 if(!response->status){
  curl_easy_getinfo(response->curl,CURLINFO_RESPONSE_CODE,&response->status);
  if(response->fields_open)response->invalid=1;
 }
 response->checkpoint(response->stream,response,bytes,used);
 return used;
}
static int fetch(const char *url,const char *etag,transfer *t,long *status){
 if(!https(url))return 0;CURL *c=curl_easy_init();if(!c)return 0;struct curl_slist *headers=curl_slist_append(NULL,t->archive_timeout_ms?"Accept: application/octet-stream":"Accept: application/json");char conditional[300];if(etag&&*etag&&!strpbrk(etag,"\r\n")){snprintf(conditional,sizeof conditional,"If-None-Match: %s",etag);struct curl_slist *next=curl_slist_append(headers,conditional);if(!next){curl_slist_free_all(headers);curl_easy_cleanup(c);return 0;}headers=next;}
#define SET(k,v) if(curl_easy_setopt(c,k,v)!=CURLE_OK)goto failed
 char range_value[32];
 if(t->range&&t->range->if_range){
  snprintf(conditional,sizeof conditional,"If-Range: %s",t->range->if_range);
  struct curl_slist *next=curl_slist_append(headers,conditional);
  if(!next)goto failed;
  headers=next;
  snprintf(range_value,sizeof range_value,"%zu-",t->range->offset);
  SET(CURLOPT_RANGE,range_value);
 }
 const char *ca=getenv("SSL_CERT_FILE");
 if(ca&&*ca)SET(CURLOPT_CAINFO,ca);
 long timeout=t->archive_timeout_ms?t->archive_timeout_ms:t->catalog_timeout_ms?t->catalog_timeout_ms:60000L;
 SET(CURLOPT_URL,url);SET(CURLOPT_HTTPHEADER,headers);SET(CURLOPT_FOLLOWLOCATION,0L);SET(CURLOPT_SSL_VERIFYPEER,1L);SET(CURLOPT_SSL_VERIFYHOST,2L);SET(CURLOPT_NOSIGNAL,1L);SET(CURLOPT_CONNECTTIMEOUT_MS,5000L);SET(CURLOPT_TIMEOUT_MS,timeout);SET(CURLOPT_WRITEDATA,t);SET(CURLOPT_HEADERDATA,t);SET(CURLOPT_NOPROGRESS,0L);SET(CURLOPT_XFERINFOFUNCTION,progress);SET(CURLOPT_XFERINFODATA,t);
 SET(CURLOPT_HEADERFUNCTION,t->range?receive_range_header:receive_header);
 if(t->range&&t->range->checkpoint){
  t->range->curl=c;
  SET(CURLOPT_WRITEFUNCTION,receive_catalog_range);
 }else{
  SET(CURLOPT_WRITEFUNCTION,receive);
 }
#if LIBCURL_VERSION_NUM >= 0x075500
 SET(CURLOPT_PROTOCOLS_STR,"https");
#else
 SET(CURLOPT_PROTOCOLS,(long)CURLPROTO_HTTPS);
#endif
 {CURLcode rc=curl_easy_perform(c);curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,status);
  if(t->range)t->range->result=rc;
  curl_slist_free_all(headers);curl_easy_cleanup(c);return rc==CURLE_OK;}
 failed:curl_slist_free_all(headers);curl_easy_cleanup(c);return 0;
#undef SET
}
static int64_t catalog_clock(void){
 struct timespec t;
 return clock_gettime(CLOCK_MONOTONIC,&t)==0?(int64_t)t.tv_sec*1000+t.tv_nsec/1000000:-1;
}

static int query_has_cursor(const char *query){
 while(query&&*query){
  size_t length=strcspn(query,"&=");
  if(length==6&&!memcmp(query,"cursor",6))return 1;
  query=strchr(query,'&');
  if(query)query++;
 }
 return 0;
}

static char *catalog_page_url(const char *base,const char *cursor){
 CURLU *u=curl_url();
 char *query=NULL,*url=NULL;
 char argument[136];
 snprintf(argument,sizeof argument,"cursor=%s",cursor);
 if(u&&curl_url_set(u,CURLUPART_URL,base,0)==CURLUE_OK){
  CURLUcode rc=curl_url_get(u,CURLUPART_QUERY,&query,CURLU_URLDECODE);
  if((rc==CURLUE_NO_QUERY||(rc==CURLUE_OK&&!query_has_cursor(query)))&&
     curl_url_set(u,CURLUPART_QUERY,argument,CURLU_APPENDQUERY)==CURLUE_OK)
   curl_url_get(u,CURLUPART_URL,&url,0);
 }
 curl_free(query);
 curl_url_cleanup(u);
 return url;
}

static int same_catalog_page(J *root,J *page){
 const char *const keys[]={"protocol","major","catalogId","title","publisher","keyId","revision","issuedAt","expiresAt"};
 for(size_t i=0;i<sizeof keys/sizeof *keys;i++){
  if(!json_object_equal(get(root,keys[i]),get(page,keys[i])))return 0;
 }
 return 1;
}

static int add_page_rows(J *root,J *page,const char *key){
 J *destination=get(root,key),*rows=get(page,key);
 size_t count=json_object_array_length(rows);
 if(json_object_array_length(destination)+count>500)return 0;
 for(size_t i=0;i<count;i++){
  J *row=json_object_get(json_object_array_get_idx(rows,i));
  if(json_object_array_add(destination,row)){
   json_object_put(row);
   return 0;
  }
 }
 return 1;
}

static J *catalog_cache_hit(dc_store *s,const char *id,const char *url,const char *key,const char *etag,J *cached){
 const char *error=valid_payload(cached)?NULL:"cached_catalog_expired";
 sqlite3_stmt *q=prep(s,"UPDATE catalog_sources SET error=? WHERE id=? AND url=? AND public_key=? AND etag=? AND enabled=1");
 if(q){db_bind(q,1,error?error:"");db_bind(q,2,id);db_bind(q,3,url);db_bind(q,4,key);db_bind(q,5,etag);}
 if(!step(q))return fail("storage_error");
 if(sqlite3_changes(s->db)!=1)return fail("catalog_source_changed");
 return error?fail(error):sources(s);
}

static J *refresh_pages(dc_store *s,const char *id,const char *url,const char *key,
                        const char *etag,J *cached,const dc_hooks *hooks){
 char cursors[CATALOG_PAGE_LIMIT][129]={{0}},chain[CATALOG_PAGE_LIMIT*64],root_etag[256]="";
 char *single_payload=NULL;
 J *root=NULL,*result=NULL;
 size_t remaining=CATALOG_TRANSFER_BYTES;
 const char *error="catalog_download_failed";
 int64_t start=catalog_clock();
 for(size_t index=0;index<CATALOG_PAGE_LIMIT;index++){
  transfer t={.limit=remaining,.hooks=hooks};
  if(progress(&t,0,0,0,0)){error="cancelled";break;}
  int64_t now=catalog_clock();
  if(start<0||now<start||now-start>=60000)break;
  t.catalog_timeout_ms=(long)(60000-(now-start));
  char *next_url=index?catalog_page_url(url,cursors[index]):NULL;
  if(index&&!next_url){error="invalid_catalog_cursor_url";break;}
  long status=0;
  int ok=fetch(index?next_url:url,index?NULL:etag,&t,&status);
  curl_free(next_url);
  remaining-=t.used;
  if(progress(&t,0,0,0,0)){free(t.bytes);error="cancelled";break;}
  if(ok&&status==304&&!index&&*etag){
   result=catalog_cache_hit(s,id,url,key,etag,cached);
   free(t.bytes);
   break;
  }
  if(!ok||status!=200){free(t.bytes);error="catalog_download_failed";break;}
  char hash[65];
  J *page=signed_page(key,t.bytes,t.used,index?NULL:&single_payload,hash,&error);
  free(t.bytes);
  if(!page)break;
  memcpy(chain+index*64,hash,64);
  if(!index)snprintf(root_etag,sizeof root_etag,"%s",t.etag);
  int matched=index?same_catalog_page(root,page)&&eq(str(page,"cursor"),cursors[index]):empty_cursor(page,"cursor");
  if(!matched){json_object_put(page);error="catalog_page_mismatch";break;}
  const char *next=str(page,"nextPage");
  if(!index)root=page;
  else if(!add_page_rows(root,page,"entries")||!add_page_rows(root,page,"withdrawals")){
   json_object_put(page);error="invalid_or_expired_catalog";break;
  }
  if(!next||!*next){
   char snapshot[65]="";
   const char *payload=single_payload;
   if(index){
    json_object_object_del(root,"cursor");
    json_object_object_del(root,"nextPage");
    dc_sha256(chain,(index+1)*64,snapshot);
    payload=json_object_to_json_string_ext(root,JSON_C_TO_STRING_PLAIN);
   }
   if(index)json_object_put(page);
   if(progress(&t,0,0,0,0)){error="cancelled";break;}
   if(!payload||strlen(payload)>CATALOG_TRANSFER_BYTES||!valid_payload(root)){
    error="invalid_or_expired_catalog";break;
   }
   result=commit_catalog(s,id,key,url,root,payload,snapshot,root_etag);
   break;
  }
  int cycle=0;
  for(size_t i=1;i<=index;i++)if(eq(next,cursors[i])){cycle=1;break;}
  int full=index+1==CATALOG_PAGE_LIMIT;
  if(!cycle&&!full)snprintf(cursors[index+1],sizeof cursors[index+1],"%s",next);
  if(index)json_object_put(page);
  if(cycle||full){error=cycle?"catalog_cursor_cycle":"catalog_page_limit";break;}
  error="catalog_download_failed";
 }
 free(single_payload);
 json_object_put(root);
 if(result)return result;
 if(!eq(error,"cancelled"))catalog_error(s,id,error);
 return fail(error);
}

static J *refresh(dc_store *s,const char *id,const dc_hooks *hooks){
 sqlite3_stmt *q=prep(s,"SELECT url,public_key,etag,payload FROM catalog_sources WHERE id=? AND enabled=1");
 if(q)db_bind(q,1,id);
 if(!q||sqlite3_step(q)!=SQLITE_ROW){sqlite3_finalize(q);return fail("source_missing_or_disabled");}
 char *url=strdup((const char*)sqlite3_column_text(q,0)),*key=strdup((const char*)sqlite3_column_text(q,1)),
      *etag=strdup((const char*)sqlite3_column_text(q,2));
 const char *raw=(const char*)sqlite3_column_text(q,3);
 J *cached=raw?dunlin_json_parse(raw,strlen(raw)):NULL;
 sqlite3_finalize(q);
 J *result=url&&key&&etag?refresh_pages(s,id,url,key,etag,cached,hooks):fail("storage_error");
 free(url);free(key);free(etag);json_object_put(cached);
 return result;
}
static int path_ok(const char *p){if(!text(p,512)||p[0]=='/'||strchr(p,'\\'))return 0;const char *a=p;for(const char *q=p;;q++){if(*q=='/'||!*q){size_t n=(size_t)(q-a);if(!n||(n==1&&a[0]=='.')||(n==2&&a[0]=='.'&&a[1]=='.'))return 0;if(!*q)break;a=q+1;}}return 1;}
static int write_catalog_bytes(int fd,const char *bytes,size_t n){
 size_t used=0;
 while(used<n){
  ssize_t k=write(fd,bytes+used,n-used);
  if(k<0&&errno==EINTR)continue;
  if(k<=0)return 0;
  used+=(size_t)k;
 }
 return 1;
}
static int write_file_mode(int root,const char *path,const char *bytes,size_t n,mode_t mode){
 char copy[513];snprintf(copy,sizeof copy,"%s",path);
 int dir=dup(root);
 if(dir<0)return 0;
 char *at=copy,*slash;
 while((slash=strchr(at,'/'))){
  *slash=0;
  int created=mkdirat(dir,at,0700)==0;
  if((!created&&errno!=EEXIST)||(created&&fsync(dir))){close(dir);return 0;}
  int next=openat(dir,at,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
  close(dir);
  if(next<0)return 0;
  dir=next;at=slash+1;
 }
 int fd=openat(dir,at,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
 if(fd<0){close(dir);return 0;}
 int ok=write_catalog_bytes(fd,bytes,n)&&(mode==0600||!fchmod(fd,mode))&&!fsync(fd);
 if(close(fd))ok=0;
 if(ok&&fsync(dir))ok=0;
 close(dir);
 return ok;
}
static int write_file(int root,const char *path,const char *bytes,size_t n){
 return write_file_mode(root,path,bytes,n,0600);
}
static int includes(J *a,const char *s){for(size_t i=0;a&&i<json_object_array_length(a);i++)if(eq(json_object_get_string(json_object_array_get_idx(a,i)),s))return 1;return 0;}
static const char *version_gate(dc_store *s,J *version,const char *kind,int require_resolved){
#if defined(__APPLE__)
 const char *platform="macos";
#elif defined(_WIN32)
 const char *platform="windows";
#else
 const char *platform="linux";
#endif
#if defined(__aarch64__) || defined(__arm64__)
 const char *arch="arm64";
#else
 const char *arch="x86_64";
#endif
 if(!includes(get(version,"platforms"),platform)||!includes(get(version,"architectures"),arch))return "platform_or_architecture_unsupported";
 if(!eq(str(get(version,"engines"),"dunlin"),"desktop@1"))return "unknown_dunlin_abi";
 if(require_resolved&&json_object_array_length(get(version,"dependencies")))return "dependencies_not_resolved";
 if(eq(kind,"skill"))return json_object_array_length(get(version,"capabilities"))?"skill_execution_capability_requires_plugin":NULL;
 if(eq(kind,"engine-assets")&&(json_object_array_length(get(version,"capabilities"))||
    json_object_array_length(get(version,"dependencies"))))return "invalid_engine_asset_metadata";
 /* Executable packages never become installable just because the UI enables a switch. */
 return dc_extension_gate(s,get(version,"engines"),kind);
}
static const char *compatibility(dc_store *s,J *version,const char *kind){
 return version_gate(s,version,kind,1);
}

static J *catalog_find_version(J *payload,const char *package,const char *version,J **entry){
 J *entries=get(payload,"entries");
 *entry=NULL;
 for(size_t i=0;i<json_object_array_length(entries);i++){
  J *candidate=json_object_array_get_idx(entries,i);
  if(!eq(str(candidate,"packageId"),package))continue;
  *entry=candidate;
  J *versions=get(candidate,"versions");
  for(size_t j=0;j<json_object_array_length(versions);j++){
   J *v=json_object_array_get_idx(versions,j);
   if(eq(str(v,"version"),version))return v;
  }
  break;
 }
 return NULL;
}

static int catalog_withdrawn(J *payload,const char *package,const char *version){
 J *withdrawals=get(payload,"withdrawals");
 for(size_t i=0;i<json_object_array_length(withdrawals);i++){
  J *item=json_object_array_get_idx(withdrawals,i);
  if(eq(str(item,"packageId"),package)&&eq(str(item,"version"),version))return 1;
 }
 return 0;
}

#include "dependency_review.inc"
static J *installed_manifest(dc_store *s,const char *source,const char *package,const char *version,const char *kind){
 if(!source||strncmp(source,"catalog:",8)||!ident(source+8)||!ident(package)||!text(version,128))return NULL;
 sqlite3_stmt *q=prep(s,"SELECT p.manifest,p.kind FROM catalog_packages p WHERE p.source=? AND p.package=? AND p.version=?"
    " AND (?4='' OR p.kind=?4) AND ((p.kind='skill' AND EXISTS(SELECT 1 FROM skill_versions v"
    " WHERE v.source='catalog:'||p.source AND v.package=p.package AND v.version=p.version AND v.quarantined=0))"
    " OR (p.kind IN('plugin','theme') AND EXISTS(SELECT 1 FROM extension_versions v"
    " WHERE v.source='catalog:'||p.source AND v.package=p.package AND v.version=p.version AND v.quarantined=0)))");
 if(q){db_bind(q,1,source+8);db_bind(q,2,package);db_bind(q,3,version);db_bind(q,4,kind);}
 J *manifest=NULL;
 if(q&&sqlite3_step(q)==SQLITE_ROW){
  const char *raw=(const char*)sqlite3_column_text(q,0);
  int length=sqlite3_column_bytes(q,0);
  if(raw&&length>0&&length<=2097152)manifest=dunlin_json_parse(raw,(size_t)length);
  if(!eq(str(manifest,"kind"),(const char*)sqlite3_column_text(q,1))||
     !eq(str(manifest,"packageId"),package)||!eq(str(manifest,"version"),version)){
   json_object_put(manifest);manifest=NULL;
  }
 }
 sqlite3_finalize(q);
 return manifest;
}

static J *manifest_dependency_pins(J *manifest){
 if(!list(manifest,"dependencies",128))return NULL;
 J *pins=get(manifest,"dependencies");
 for(size_t i=0;i<json_object_array_length(pins);i++){
  dunlin_catalog_key key;
  if(!review_dependency(NULL,manifest,i,&key))return NULL;
 }
 return pins;
}

J *dc_catalog_skill_dependencies(dc_store *s,const char *source,const char *package,const char *version){
 J *manifest=installed_manifest(s,source,package,version,"skill");
 J *pins=json_object_get(manifest_dependency_pins(manifest));
 json_object_put(manifest);
 return pins;
}

#include "runtime_dependencies.inc"
static void clear_directory(int fd){
 DIR *dir=fdopendir(dup(fd));if(!dir)return;struct dirent *e;while((e=readdir(dir))){if(!strcmp(e->d_name,".")||!strcmp(e->d_name,".."))continue;struct stat st;if(fstatat(fd,e->d_name,&st,AT_SYMLINK_NOFOLLOW))continue;if(S_ISDIR(st.st_mode)){int child=openat(fd,e->d_name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(child>=0){clear_directory(child);close(child);unlinkat(fd,e->d_name,AT_REMOVEDIR);}}else unlinkat(fd,e->d_name,0);}closedir(dir);
}
static J *install_engine_assets(dc_store *,J *,const dc_hooks *);
#include "archive_install.inc"
#include "batch_install.inc"
#include "engine_assets.inc"
#include "discovery.h"
#include "npm_install.h"
J *dc_catalog_read(dc_store *s,J *r){
 const char *op=str(r,"op");
 if(!op||(!eq(op,"catalog.list")&&!eq(op,"catalog.community.list"))||json_object_object_length(r)!=1)
  return fail("invalid_catalog_request");
 if(!dc_reader_snapshot_begin(s))return fail("storage_error");
 J *out=NULL;
 if(eq(op,"catalog.list"))out=source_config_view(s);
 else{
  J *config=discovery_read(s,0);
  out=config?discovery_list(s,config):fail("community_config_invalid");
  json_object_put(config);
 }
 if(!dc_reader_snapshot_end(s)){json_object_put(out);return fail("storage_error");}
 return out;
}
J *dc_catalog_request(dc_store *s,J *r,const dc_hooks *hooks){
 const char *op=str(r,"op");if(!op)return fail("invalid_catalog_request");if(eq(op,"catalog.npm.versions"))return npm_versions(r,hooks);if(eq(op,"catalog.npm.install"))return npm_install(s,r,hooks);if(!strncmp(op,"catalog.community.",18))return discovery_request(s,r,hooks);if(eq(op,"catalog.config")){char path[PATH_MAX];if(!source_path(s,path))return fail("source_config_path_invalid");J *data=json_object_new_object();json_object_object_add(data,"path",json_object_new_string(path));return reply(1,NULL,data);}const char *config_error=source_config_sync(s);if(config_error)return fail(config_error);if(eq(op,"catalog.list"))return sources(s);const char *id=str(r,"id");
 if(eq(op,"catalog.add")){
  const char *url=str(r,"url"),*key=str(r,"publicKey"),*title=str(r,"title");if(!ident(id)||!https(url)||!hex(key,64)||!text(title,256))return fail("invalid_source_or_public_key");if(!sql(s,"BEGIN IMMEDIATE"))return fail("storage_error");sqlite3_stmt *q=prep(s,"INSERT INTO catalog_sources(id,url,title,public_key) VALUES(?,?,?,?)");if(q){db_bind(q,1,id);db_bind(q,2,url);db_bind(q,3,title);db_bind(q,4,key);}if(!step(q)){sql(s,"ROLLBACK");return fail("source_already_exists_or_storage_error");}const char *error=source_config_finish(s);return error?fail(error):sources(s);
 }
 if(eq(op,"catalog.planInstall"))return dependency_review(s,r,NULL);
 if(eq(op,"catalog.installPlan"))return install_plan(s,r,hooks);
 if(eq(op,"catalog.installEngineAssets"))return install_engine_assets(s,r,hooks);
 if(eq(op,"catalog.install"))return install(s,r,hooks);if(!ident(id))return fail("invalid_source_id");
 if(eq(op,"catalog.verify"))return accept_catalog(s,id,str(r,"envelope"));
 if(eq(op,"catalog.refresh"))return refresh(s,id,hooks);
 if(eq(op,"catalog.remove")||eq(op,"catalog.restore")||eq(op,"catalog.rename")){
  if(eq(op,"catalog.rename")&&!text(str(r,"title"),256))return fail("invalid_source_or_public_key");
  if(!sql(s,"BEGIN IMMEDIATE"))return fail("storage_error");
  sqlite3_stmt *q=prep(s,eq(op,"catalog.rename")?"UPDATE catalog_sources SET title=? WHERE id=?":"UPDATE catalog_sources SET enabled=? WHERE id=?");
  if(q){if(eq(op,"catalog.rename"))db_bind(q,1,str(r,"title"));else sqlite3_bind_int(q,1,eq(op,"catalog.restore"));db_bind(q,2,id);}
  if(!step(q)||sqlite3_changes(s->db)!=1){sql(s,"ROLLBACK");return fail("source_missing_or_storage_error");}
  const char *error=source_config_finish(s);return error?fail(error):sources(s);
 }
 return fail("unsupported_catalog_operation");
}
char *dc_catalog_call(dc_store *s,const char *raw,const dc_hooks *hooks){
 if(!s||!raw||strlen(raw)>16777216)return NULL;J *r=dunlin_json_parse(raw,strlen(raw));J *out=json_object_is_type(r,json_type_object)?dc_catalog_request(s,r,hooks):fail("invalid_catalog_json");char *result=out?strdup(json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN)):NULL;json_object_put(out);json_object_put(r);return result;
}
