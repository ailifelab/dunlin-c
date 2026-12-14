/* Private macOS Compose interpolation. No process environment, shell or file
 * includes. Caller owns env/JSON; strings are bounded to the config byte cap. */
#include <errno.h>
#include <ctype.h>
static _Thread_local char compose_error[768];
static const char compose_name_warning[]="top-level name ignored, project derived from workspace identity";
static int env_key(const char *s,size_t n){
 if(!n||n>128||!(isalpha((unsigned char)*s)||*s=='_'))return 0;
 for(size_t i=1;i<n;i++)if(!(isalnum((unsigned char)s[i])||s[i]=='_'))return 0;
 return 1;
}
static int env_forbidden(const char *s){return strstr(s,"$(")||strchr(s,'`')||strstr(s,"${");}
static J *compose_env(int root,const char **error){
 J *env=json_object_new_object();if(!env)return NULL;
 struct stat st;
 if(fstatat(root,".env",&st,AT_SYMLINK_NOFOLLOW)){
  if(errno==ENOENT)return env;
  *error="workspace .env unavailable";goto fail;
 }
 int fd=dc_project_open_relative(root,".env",0);
 *error=".env must be a regular no-follow file inside the bound workspace";
 if(fd<0)goto fail;
 if(fstat(fd,&st)||st.st_size<0||st.st_size>1048576){close(fd);goto fail;}
 char *bytes=calloc((size_t)st.st_size+1,1);if(!bytes){close(fd);goto fail;}
 size_t n=0;while(n<(size_t)st.st_size){ssize_t got=read(fd,bytes+n,(size_t)st.st_size-n);if(got<0&&errno==EINTR)continue;if(got<=0)break;n+=(size_t)got;}close(fd);
 if(n!=(size_t)st.st_size||memchr(bytes,0,n)||!ah_utf8_text(bytes,n)){free(bytes);goto fail;}
 char *cursor=bytes;
 while(cursor&&*cursor){
  char *line=cursor,*next=strchr(cursor,'\n');if(next)*next++=0;cursor=next;
  size_t len=strlen(line);if(len&&line[len-1]=='\r')line[--len]=0;
  while(*line==' '||*line=='\t')line++;
  if(!*line||*line=='#')continue;
  char *eq=strchr(line,'=');if(!eq||!env_key(line,(size_t)(eq-line))){*error="invalid workspace .env assignment (literal KEY=value required)";free(bytes);goto fail;}
  *eq++=0;len=strlen(eq);
  if(len>=2&&(eq[0]=='\''||eq[0]=='"')&&eq[len-1]==eq[0]){eq[len-1]=0;eq++;}
  if(env_forbidden(eq)){*error="workspace .env rejects command substitution, backticks and nested interpolation";free(bytes);goto fail;}
  if(get(env,line)){*error="duplicate workspace .env variable";free(bytes);goto fail;}
  J *v=json_object_new_string(eq);if(!v||json_object_object_add(env,line,v)){json_object_put(v);free(bytes);goto fail;}
 }
 free(bytes);return env;
fail:json_object_put(env);return NULL;
}
static J *compose_expand_string(const char *s,J *env,size_t *budget,const char **error){
 if(strstr(s,"$(")||strchr(s,'`')){*error="Compose rejects command substitution and backticks";return NULL;}
 char *out=malloc(1048577);if(!out)return NULL;size_t used=0;
 for(size_t i=0;s[i];){
  const char *part=s+i;size_t n=1;
  if(s[i]=='$'){
   if(s[i+1]!='{'){*error="Compose supports only ${VAR}, ${VAR:?message}, ${VAR:-literal}";goto fail;}
   const char *start=s+i+2,*end=strchr(start,'}');if(!end){*error="unterminated Compose variable";goto fail;}
   const char *op=memchr(start,':',(size_t)(end-start));size_t keylen=(size_t)((op?op:end)-start);
   if(!env_key(start,keylen)||(op&&(op+1>=end||(op[1]!='?'&&op[1]!='-')))){
    *error="unsupported Compose variable expression; nested/default substitutions are forbidden";goto fail;
   }
   char key[129];memcpy(key,start,keylen);key[keylen]=0;
   if(op){for(const char *p=op+2;p<end;p++)if(*p=='$'||*p=='`'||*p=='{'||*p=='}'){*error="Compose default/message must be literal; no nested interpolation or command substitution";goto fail;}}
   const char *value=str(get(env,key));
   if(value&&(*value||!op)){part=value;n=strlen(value);}
   else if(op&&op[1]=='-'){part=op+2;n=(size_t)(end-part);}
   else{
    if(op&&op[1]=='?')snprintf(compose_error,sizeof compose_error,"Compose variable %s missing: %.*s",key,(int)(end-op-2),op+2);
    else snprintf(compose_error,sizeof compose_error,"Compose variable %s missing from bound workspace .env",key);
    *error=compose_error;goto fail;
   }
   i=(size_t)(end-s)+1;
  }else i++;
  if(n>1048576-used){*error="expanded Compose scalar exceeds byte limit";goto fail;}
  memcpy(out+used,part,n);used+=n;
 }
 if(used>*budget){*error="expanded Compose total exceeds byte limit";goto fail;}*budget-=used;
 out[used]=0;J *v=json_object_new_string_len(out,(int)used);free(out);return v;
fail:free(out);return NULL;
}
static int compose_expand(J *v,J *env,unsigned depth,size_t *budget,const char **error){
 if(depth>32)return 0;
 if(json_object_is_type(v,json_type_object)){
  json_object_object_foreach(v,k,x){
   if(strchr(k,'$')||strchr(k,'`')){*error="Compose mapping keys must be literal";return 0;}
   if(json_object_is_type(x,json_type_string)){
    const char *s=str(x);if(!s||strlen(s)!=(size_t)json_object_get_string_len(x))return 0;
    J *value=compose_expand_string(s,env,budget,error);if(!value)return 0;
    if(json_object_object_add(v,k,value)){json_object_put(value);return 0;}
   }else if(!compose_expand(x,env,depth+1,budget,error))return 0;
  }
 }else if(json_object_is_type(v,json_type_array)){
  for(size_t i=0;i<json_object_array_length(v);i++){
   J *x=json_object_array_get_idx(v,i);
   if(json_object_is_type(x,json_type_string)){
    const char *s=str(x);if(!s||strlen(s)!=(size_t)json_object_get_string_len(x))return 0;
    J *value=compose_expand_string(s,env,budget,error);if(!value)return 0;
    if(json_object_array_put_idx(v,i,value)){json_object_put(value);return 0;}
   }else if(!compose_expand(x,env,depth+1,budget,error))return 0;
  }
 }
 return 1;
}
/* Docker receives fully resolved JSON. Escape literal dollars so Compose never
 * resolves them using its own environment/.env interpolation engine. */
static int compose_escape(J *v,unsigned depth){
 if(depth>32)return 0;
 if(json_object_is_type(v,json_type_object)){
  json_object_object_foreach(v,k,x){
   if(json_object_is_type(x,json_type_string)){
    const char *s=str(x);size_t n=strlen(s);if(n>1048576)return 0;
    char *p=malloc(n*2+1);if(!p)return 0;size_t at=0;
    for(size_t i=0;i<n;i++){p[at++]=s[i];if(s[i]=='$')p[at++]='$';}p[at]=0;
    J *value=json_object_new_string_len(p,(int)at);free(p);if(!value)return 0;
    if(json_object_object_add(v,k,value)){json_object_put(value);return 0;}
   }else if(!compose_escape(x,depth+1))return 0;
  }
 }else if(json_object_is_type(v,json_type_array)){
  for(size_t i=0;i<json_object_array_length(v);i++){
   J *x=json_object_array_get_idx(v,i);
   if(json_object_is_type(x,json_type_string)){
    J *box=json_object_new_object();if(!box)return 0;
    json_object_object_add(box,"value",json_object_get(x));int ok=compose_escape(box,depth+1);
    if(ok)ok=!json_object_array_put_idx(v,i,json_object_get(get(box,"value")));
    json_object_put(box);if(!ok)return 0;
   }else if(!compose_escape(x,depth+1))return 0;
  }
 }
 return 1;
}
