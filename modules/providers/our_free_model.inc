/* Read the documented local gateway settings, separate from imported provider
 * configurations, upstream account tokens and the standalone LAN relay. */
int dc_ofm_is_forward_key(const char *value){
 return value&&strlen(value)==36&&!strncmp(value,"ofm-",4)&&
    strspn(value+4,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==32;
}
void dc_ofm_free_key(char *value){
 if(value){
  volatile char *byte=value;
  size_t size=strlen(value);
  while(size--)*byte++=0;
  free(value);
 }
}
static int ofm_host(const char *host){
 return eq(host,"127.0.0.1")||eq(host,"::1")||eq(host,"localhost");
}
int dc_ofm_is_loopback_url(const char *value){
 if(!value)return 0;
 const char *prefixes[]={"http://127.0.0.1:","http://[::1]:"};
 for(size_t i=0;i<sizeof prefixes/sizeof prefixes[0];i++){
  size_t n=strlen(prefixes[i]);
  if(strncmp(value,prefixes[i],n))continue;
  const char *port=value+n;
  size_t digits=strspn(port,"0123456789");
  if(!digits||digits>5||port[0]=='0'||strcmp(port+digits,"/v1"))return 0;
  return strtoul(port,NULL,10)<=65535;
 }
 return 0;
}
static int ofm_port(J *value){
 if(!json_object_is_type(value,json_type_int)||json_object_get_uint64(value)>65535)return -1;
 int64_t port=json_object_get_int64(value);
 return port>=0?(int)port:-1;
}
static char *ofm_read_file(const char *path,size_t *size){
 if(!path||!*path)return NULL;
 int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
 if(fd<0)return NULL;
 struct stat st,after;
 char *bytes=NULL;
 if(!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_uid==geteuid()&&
    st.st_nlink==1&&!(st.st_mode&077)&&st.st_size>0&&st.st_size<=1048576){
  size_t length=(size_t)st.st_size,used=0;
  bytes=malloc(length+1);
  if(bytes){
   while(used<length){
    ssize_t n=read(fd,bytes+used,length-used);
    if(n<0&&errno==EINTR)continue;
    if(n<=0)break;
    used+=(size_t)n;
   }
   bytes[used]='\0';
   if(used!=length||fstat(fd,&after)||st.st_size!=after.st_size||
      st.st_mtime!=after.st_mtime||st.st_ctime!=after.st_ctime){
    volatile char *p=bytes;while(used--)*p++=0;
    free(bytes);bytes=NULL;
   }else *size=used;
  }
 }
 close(fd);
 return bytes;
}
dc_ofm_result dc_ofm_read_settings(const char *path,const char *address,char **endpoint,char **bearer){
 if(endpoint)*endpoint=NULL;
 if(bearer)*bearer=NULL;
 if(!endpoint||!bearer||endpoint==bearer)return DC_OFM_FORMAT;
 if(address&&*address&&!dc_ofm_is_loopback_url(address))return DC_OFM_ADDRESS_INVALID;
 size_t size=0;
 char *bytes=ofm_read_file(path,&size);
 if(!bytes)return DC_OFM_FILE;
 J *settings=dunlin_json_parse(bytes,size);
 volatile char *clear=bytes;while(size--)*clear++=0;
 free(bytes);
 dc_ofm_result result=DC_OFM_FORMAT;
 if(!json_object_is_type(settings,json_type_object))goto done;
 const char *key=text(settings,"forwardKey");
 if(!dc_ofm_is_forward_key(key)){result=DC_OFM_NO_KEY;goto done;}
 J *enabled=get(settings,"enabled");
 if(enabled&&!json_object_is_type(enabled,json_type_boolean))goto done;
 if(enabled&&!json_object_get_boolean(enabled)){result=DC_OFM_DISABLED;goto done;}
 J *port_value=get(settings,"standalonePort");
 const char *host="127.0.0.1";
 if(!port_value){
  J *forward=get(settings,"forward"),*on=get(forward,"enabled");
  if(!json_object_is_type(forward,json_type_object))goto done;
  if(!json_object_is_type(on,json_type_boolean)||!json_object_get_boolean(on)){
   result=DC_OFM_DISABLED;goto done;
  }
  if(get(forward,"host"))host=text(forward,"host");
  /* The upstream bind resolver also accepts a bracketed IPv6 literal. */
  if(eq(host,"[::1]"))host="::1";
  if(!ofm_host(host)){result=DC_OFM_ADDRESS_INVALID;goto done;}
  port_value=get(forward,"port");
 }
 int port=port_value?ofm_port(port_value):0;
 if(port<0)goto done;
 /* The upstream listener binds the first loopback address returned by its
  * resolver. A configured localhost alone does not identify the listener. */
 if((!address||!*address)&&(!port||eq(host,"localhost"))){
  result=DC_OFM_ADDRESS_NEEDED;goto done;
 }
 char local[96];
 snprintf(local,sizeof local,"http://%s:%d/v1",eq(host,"::1")?"[::1]":"127.0.0.1",port);
 *endpoint=strdup(address&&*address?address:local);
 *bearer=strdup(key);
 if(!*endpoint||!*bearer){
  free(*endpoint);dc_ofm_free_key(*bearer);*endpoint=NULL;*bearer=NULL;
  result=DC_OFM_MEMORY;
 }else result=DC_OFM_OK;
done:
 json_object_put(settings);
 return result;
}
