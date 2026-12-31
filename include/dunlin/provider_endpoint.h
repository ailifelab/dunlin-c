#ifndef DUNLIN_PROVIDER_ENDPOINT_H
#define DUNLIN_PROVIDER_ENDPOINT_H
#include <stddef.h>
#include <string.h>
/* Accept an API root or its exact, protocol-specific inference URL. Never
 * alter host, query, arbitrary proxy prefix, or credential destination. */
static inline int dc_provider_base(const char *url,const char *protocol,char *out,size_t size){
 if(!url||!protocol||!out)return 0;
 size_t n=strlen(url);while(n&&url[n-1]=='/')n--;
 const char *suffix=!strcmp(protocol,"chat")?"/chat/completions":!strcmp(protocol,"responses")?"/responses":!strcmp(protocol,"anthropic")?"/messages":!strcmp(protocol,"ollama")?"/chat":NULL;
 const char *authority=strstr(url,"://"),*path=authority?strchr(authority+3,'/'):NULL;
 if(suffix&&path){size_t k=strlen(suffix);if(n>=k&&(size_t)(path-url)<=n-k&&!memcmp(url+n-k,suffix,k))n-=k;}
 if(n>=size)return 0;
 memcpy(out,url,n);
 out[n]=0;
 return 1;
}
#endif
