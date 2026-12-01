#include "dunlin/local_embedding.h"
#include "dunlin/compact/json.h"

#include <curl/curl.h>
#include <json-c/json.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct json_object J;
enum { EMBED_MAX_INPUT = 16384, EMBED_MAX_RESPONSE = 262144, EMBED_MAX_COEFFICIENTS = 4096 };

typedef struct {
    const dc_local_embedding *options;
    char *bytes;
    size_t size;
    int overflow;
} Transfer;

static int stopped(const dc_local_embedding *options)
{
    return options->cancelled && options->cancelled(options->context);
}

static int progress(void *context,curl_off_t total,curl_off_t received,curl_off_t uploading,curl_off_t sent)
{
    (void)total;
    (void)received;
    (void)uploading;
    (void)sent;
    return stopped(((Transfer *)context)->options);
}

static size_t receive(char *bytes,size_t width,size_t count,void *context)
{
    Transfer *transfer = context;
    if (width && count > (EMBED_MAX_RESPONSE - transfer->size)/width) {
        transfer->overflow = 1;
        return 0;
    }
    size_t size = width*count;
    memcpy(transfer->bytes + transfer->size, bytes, size);
    transfer->size += size;
    return size;
}

static int add_string(J *object,const char *key,const char *text)
{
    J *value = json_object_new_string(text);
    if (value && json_object_object_add(object,key,value)==0) return 1;
    json_object_put(value);
    return 0;
}

static int valid_bearer(const char *value)
{
    if (!value) return 1;
    if (!*value || strlen(value)>4096) return 0;
    for (const unsigned char *p=(const unsigned char *)value;*p;p++)
        if (*p<0x21 || *p>0x7e) return 0;
    return 1;
}

static int read_vector(const Transfer *transfer,const char *model,size_t dimensions,double *output)
{
    J *reply=dunlin_json_parse(transfer->bytes,transfer->size);
    J *name=json_object_object_get(reply,"model"),*rows=json_object_object_get(reply,"data");
    int valid=json_object_is_type(name,json_type_string) &&
        (size_t)json_object_get_string_len(name)==strlen(model) &&
        !strcmp(model,json_object_get_string(name)) &&
        json_object_is_type(rows,json_type_array) && json_object_array_length(rows)==1;
    if (valid) {
        J *item=json_object_array_get_idx(rows,0),*index=json_object_object_get(item,"index");
        J *vector=json_object_object_get(item,"embedding");
        valid=json_object_is_type(index,json_type_int) && json_object_get_int64(index)==0 &&
            json_object_is_type(vector,json_type_array) && json_object_array_length(vector)==dimensions;
        double values[EMBED_MAX_COEFFICIENTS];
        int nonzero=0;
        for (size_t i=0;valid && i<dimensions;i++) {
            J *value=json_object_array_get_idx(vector,i);
            values[i]=json_object_get_double(value);
            valid=(json_object_is_type(value,json_type_int)||json_object_is_type(value,json_type_double)) &&
                isfinite(values[i]);
            nonzero|=values[i]!=0;
        }
        valid=valid && nonzero;
        if (valid && !stopped(transfer->options)) memcpy(output,values,dimensions*sizeof *values);
        else valid=0;
    }
    json_object_put(reply);
    return valid;
}

dc_embed_result dc_local_embedding_generate(const dc_local_embedding *options,const char *model,
                                            const char *text,size_t dimensions,double *output)
{
    if (!options || !options->port || (options->ipv6!=0 && options->ipv6!=1) ||
        options->timeout_ms>60000 || !valid_bearer(options->bearer) || !model || !*model ||
        strlen(model)>128 || !text || !*text || strlen(text)>EMBED_MAX_INPUT ||
        !output || !dimensions || dimensions>EMBED_MAX_COEFFICIENTS) return DC_EMBED_INVALID;
    if (stopped(options)) return DC_EMBED_CANCELLED;

    dc_embed_result result=DC_EMBED_TRANSPORT;
    Transfer transfer={.options=options};
    char url[64];
    snprintf(url,sizeof url,"http://%s:%u/v1/embeddings",options->ipv6?"[::1]":"127.0.0.1",
             (unsigned)options->port);
    J *request=json_object_new_object();
    CURL *curl=curl_easy_init();
    struct curl_slist *headers=curl_slist_append(NULL,"Content-Type: application/json");
    if (!request || !curl || !headers ||
        !add_string(request,"model",model) || !add_string(request,"input",text) ||
        !add_string(request,"encoding_format","float")) goto done;
    const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
    if (!wire) goto done;
    J *checked=dunlin_json_parse(wire,strlen(wire));
    if (!checked) {result=DC_EMBED_INVALID;goto done;}
    json_object_put(checked);
    transfer.bytes=malloc(EMBED_MAX_RESPONSE);
    if (!transfer.bytes) goto done;
    long timeout=options->timeout_ms?(long)options->timeout_ms:15000L;

#define SET(key,value) do { if (curl_easy_setopt(curl,key,value)!=CURLE_OK) goto done; } while (0)
    SET(CURLOPT_URL,url);
    SET(CURLOPT_PROTOCOLS_STR,"http");
    SET(CURLOPT_PROXY,"");
    SET(CURLOPT_NETRC,CURL_NETRC_IGNORED);
    SET(CURLOPT_FOLLOWLOCATION,0L);
    SET(CURLOPT_NOSIGNAL,1L);
    SET(CURLOPT_CONNECTTIMEOUT_MS,timeout<2000?timeout:2000L);
    SET(CURLOPT_TIMEOUT_MS,timeout);
    SET(CURLOPT_HTTPHEADER,headers);
    SET(CURLOPT_POSTFIELDS,wire);
    SET(CURLOPT_POSTFIELDSIZE_LARGE,(curl_off_t)strlen(wire));
    SET(CURLOPT_WRITEFUNCTION,receive);
    SET(CURLOPT_WRITEDATA,&transfer);
    SET(CURLOPT_NOPROGRESS,0L);
    SET(CURLOPT_XFERINFOFUNCTION,progress);
    SET(CURLOPT_XFERINFODATA,&transfer);
    if (options->bearer) {
        SET(CURLOPT_HTTPAUTH,(long)CURLAUTH_BEARER);
        SET(CURLOPT_XOAUTH2_BEARER,options->bearer);
    }
#undef SET

    if (stopped(options)) {result=DC_EMBED_CANCELLED;goto done;}
    CURLcode transferred=curl_easy_perform(curl);
    long status=0;
    if (transferred==CURLE_ABORTED_BY_CALLBACK || stopped(options)) result=DC_EMBED_CANCELLED;
    else if (transferred==CURLE_OPERATION_TIMEDOUT) result=DC_EMBED_TIMEOUT;
    else if (transfer.overflow) result=DC_EMBED_RESPONSE;
    else if (transferred==CURLE_OK && curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&status)==CURLE_OK) {
        if (status==401 || status==403) result=DC_EMBED_AUTH;
        else if (status<200 || status>=300) result=DC_EMBED_HTTP;
        else if (read_vector(&transfer,model,dimensions,output)) result=DC_EMBED_OK;
        else result=stopped(options)?DC_EMBED_CANCELLED:DC_EMBED_RESPONSE;
    }
done:
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);
    free(transfer.bytes);
    json_object_put(request);
    return result;
}
