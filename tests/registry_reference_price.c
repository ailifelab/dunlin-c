#define _POSIX_C_SOURCE 200809L
#include "../desktop/config_registry.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
typedef struct json_object J;
static time_t fixture_now=1796457600;
/* Only the separately compiled registry TU uses this deterministic C-clock
 * boundary. Observation JSON cannot choose or renew a timestamp. */
time_t dc_reference_fixture_time(time_t *out){if(out)*out=fixture_now;return fixture_now;}
static J *field(J *o,const char *k){J *v=NULL;json_object_object_get_ex(o,k,&v);return v;}
static const char *wire(J *o){return json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN);}
static J *request(dc_store *s,const char *encoded){J *r=json_tokener_parse(encoded);assert(r);J *v=dc_config_request(s,r);json_object_put(r);assert(v);return v;}
static J *registry(dc_store *s){J *v=request(s,"{\"op\":\"config.list\"}");assert(json_object_get_boolean(field(v,"ok")));J *data=json_object_get(field(v,"data"));json_object_put(v);return data;}
static J *read_price(dc_store *s,int64_t revision){
 char *encoded=dc_read_model_reference_price(s,"owned-model",revision);
 assert(encoded);J *v=json_tokener_parse(encoded);dc_free(encoded);assert(v);return v;
}
static J *observe(dc_store *s,int64_t revision,const char *rate,const char *provider){
 J *o=json_object_new_object();json_object_object_add(o,"schemaVersion",json_object_new_int(1));
 json_object_object_add(o,"sourceURL",json_object_new_string("https://models.dev/api.json"));
 json_object_object_add(o,"provider",json_object_new_string(provider));
 json_object_object_add(o,"api",json_object_new_string("https://api.deepseek.com"));
 json_object_object_add(o,"model",json_object_new_string("deepseek-flash"));
 if(rate)json_object_object_add(o,"inputRate",json_object_new_string(rate));
 json_object_object_add(o,"catalogSHA256",json_object_new_string("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
 char *encoded=dc_observe_model_reference_price(s,"owned-model",revision,wire(o));json_object_put(o);assert(encoded);
 J *v=json_tokener_parse(encoded);dc_free(encoded);assert(v);return v;
}
int main(int argc,char **argv){
 assert(argc==2);dc_store *s=dc_open(argv[1]);assert(s);assert(dc_config_schema(s));
 J *saved=request(s,"{\"op\":\"config.save\",\"revision\":0,\"models\":[{\"id\":\"owned-model\",\"name\":\"Owned official-route fixture\",\"providerID\":\"deepseek-account\",\"endpoint\":\"https://api.deepseek.com/anthropic\",\"model\":\"deepseek-flash\",\"protocolName\":\"anthropic\",\"authentication\":\"deepseek-account\",\"credentialID\":\"owned-public-reference\",\"credentialRevision\":1,\"maxOutput\":128,\"deploymentLimit\":32768,\"outputLimit\":4096,\"contextReserve\":128}],\"providers\":[{\"id\":\"deepseek-account\",\"name\":\"Owned official provider fixture\",\"endpoint\":\"https://api.deepseek.com/anthropic\",\"protocolName\":\"anthropic\",\"authentication\":\"deepseek-account\",\"credentialID\":\"owned-public-reference\",\"credentialRevision\":1}]}");
 if(!json_object_get_boolean(field(saved,"ok")))fprintf(stderr,"initial config %s\n",wire(saved));
 assert(json_object_get_boolean(field(saved,"ok")));int64_t rev=json_object_get_int64(field(field(saved,"data"),"revision"));json_object_put(saved);
 J *cached=read_price(s,rev);assert(!json_object_get_boolean(field(cached,"ok")));json_object_put(cached);
 J *fake=request(s,"{\"op\":\"config.referencePrice.observe\",\"schemaVersion\":1}");assert(!json_object_get_boolean(field(fake,"ok")));json_object_put(fake);
 J *o=observe(s,rev,"0.150000000000000000","deepseek");if(!json_object_get_boolean(field(o,"ok")))fprintf(stderr,"observe %s\n",wire(o));assert(json_object_get_boolean(field(o,"ok")));
 J *price=field(o,"data");assert(!strcmp(json_object_get_string(field(price,"inputRate")),"0.15"));
 assert(json_object_get_int64(field(price,"observedAt"))==fixture_now&&json_object_get_int64(field(price,"validUntil"))==fixture_now+21600);
 char quote_id[65];snprintf(quote_id,sizeof quote_id,"%s",json_object_get_string(field(price,"id")));
 cached=read_price(s,rev);assert(json_object_get_boolean(field(cached,"ok")));
 assert(json_object_equal(field(cached,"data"),price));json_object_put(cached);
 cached=read_price(s,rev-1);assert(!json_object_get_boolean(field(cached,"ok")));json_object_put(cached);
 J *unchanged=registry(s);assert(json_object_get_int64(field(unchanged,"revision"))==rev);json_object_put(unchanged);json_object_put(o);
 dc_context_input_quote quote;J *public_quote=NULL;int64_t serial=0;
 assert(dc_config_reference_quote(s,"owned-model",quote_id,&quote,&public_quote,&serial)==1);
 assert(quote.known&&quote.numerator==3&&quote.denominator==20&&serial==1);json_object_put(public_quote);
 const char *invalid[]={NULL,"-1","NaN","1e-2","0.1234567890123456789","18446744073709551616",""};
 for(unsigned i=0;i<sizeof invalid/sizeof *invalid;i++){o=observe(s,rev,invalid[i],"deepseek");assert(!json_object_get_boolean(field(o,"ok")));json_object_put(o);}
 o=observe(s,rev,"0.15","other-provider");assert(!json_object_get_boolean(field(o,"ok")));json_object_put(o);
 o=observe(s,rev-1,"0.15","deepseek");assert(!json_object_get_boolean(field(o,"ok")));json_object_put(o);
 o=observe(s,rev,"0.000","deepseek");assert(json_object_get_boolean(field(o,"ok")));const char *zero_id=json_object_get_string(field(field(o,"data"),"id"));
 assert(strcmp(quote_id,zero_id));assert(dc_config_reference_quote(s,"owned-model",zero_id,&quote,&public_quote,&serial)==1);
 assert(quote.known&&quote.numerator==0&&quote.denominator==1&&serial==2);json_object_put(public_quote);json_object_put(o);
 cached=read_price(s,rev);assert(json_object_get_boolean(field(cached,"ok")));
 assert(!strcmp(json_object_get_string(field(field(cached,"data"),"inputRate")),"0"));json_object_put(cached);
 o=observe(s,rev,"0.15","deepseek");assert(json_object_get_boolean(field(o,"ok")));const char *again=json_object_get_string(field(field(o,"data"),"id"));assert(strcmp(quote_id,again));
 assert(dc_config_reference_quote(s,"owned-model",quote_id,&quote,&public_quote,&serial)==0);
 assert(dc_config_reference_quote(s,"owned-model",again,&quote,&public_quote,&serial)==1&&serial==3);json_object_put(public_quote);
 fixture_now+=21600;assert((uint64_t)fixture_now==quote.valid_until); /* Reader preserves dated quote; policy checks expiry. */
 assert(dc_config_reference_quote(s,"owned-model",again,&quote,&public_quote,&serial)==1);json_object_put(public_quote);
 cached=read_price(s,rev);assert(!json_object_get_boolean(field(cached,"ok")));
 assert(!strcmp(json_object_get_string(field(cached,"error")),"reference_price_unavailable"));json_object_put(cached);
 J *draft=json_tokener_parse("{\"modelLimit\":1000000,\"deploymentLimit\":1000000,\"selectedLimit\":4096,\"outputLimit\":4096,\"requestedOutput\":128,\"reserve\":128}");
 dc_context_capabilities caps;uint64_t limit=0;J *bindings=NULL;char route[65];
 assert(dc_config_reference_policy(s,"owned-model",rev,draft,&caps,&limit,&bindings,route)==0); /* Plain declarations are not authority. */
 char *confirmed=dc_confirm_model_deployment(s,"owned-model",rev,"{\"contextLimit\":32768,\"outputLimit\":4096}");assert(confirmed);
 J *confirmation=json_tokener_parse(confirmed);dc_free(confirmed);if(!json_object_get_boolean(field(confirmation,"ok")))fprintf(stderr,"confirm %s\n",wire(confirmation));assert(json_object_get_boolean(field(confirmation,"ok")));json_object_put(confirmation);
 unchanged=registry(s);rev=json_object_get_int64(field(unchanged,"revision"));json_object_put(unchanged);
 assert(dc_config_reference_policy(s,"owned-model",rev,draft,&caps,&limit,&bindings,route)==1);
 assert(caps.deployment_limit==32768&&caps.client_limit==1000000);json_object_put(bindings);
 json_object_object_add(draft,"deploymentLimit",json_object_new_int(8192));
 assert(dc_config_reference_policy(s,"owned-model",rev,draft,&caps,&limit,&bindings,route)==1&&caps.client_limit==8192);json_object_put(bindings);
 json_object_put(draft);json_object_put(o);dc_close(s);
 puts("PASS native-host quote origin/route/exact decimal/zero/missing/stale revision/ABA/C-clock TTL; no registry bump; authentic saved deployment intersects draft without inflation. Fixtures only; no live catalog/account/model/credential reads.");return 0;
}
