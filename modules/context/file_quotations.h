/* 已结算文件页的引用只作证据，不改变工具权限。偏移指向原始 UTF-8 字节，
 * 不在分隔符附近拼接两段不连续的原文。 */
static int file_span(J *quotes,const char *text,size_t start,size_t end){
 while(start<end&&((unsigned char)text[start]&192)==128)start++;
 while(end>start&&((unsigned char)text[end]&192)==128)end--;
 if(start>=end)return 1;
 J *q=json_object_new_object();
 if(!q||!gs_add(q,"pageByte",json_object_new_uint64(start))||
    !gs_add(q,"quote",json_object_new_string_len(text+start,(int)(end-start)))){
  json_object_put(q);return 0;
 }
 return gs_push(quotes,q);
}
static J *file_interior(J *page){
 const char *text=gs_text(get(page,"text"));
 if(!text||!str(page,"path")||!str(page,"sha256")||strlen(str(page,"sha256"))!=64||
    !json_object_is_type(get(page,"offset"),json_type_int)||!json_object_is_type(get(page,"nextOffset"),json_type_int))return NULL;
 int64_t a=json_object_get_int64(get(page,"offset")),b=json_object_get_int64(get(page,"nextOffset"));
 size_t n=strlen(text);
 if(n<4096||a<0||b<a||(uint64_t)(b-a)!=n)return NULL;
 J *quotes=json_object_new_array();
 if(!quotes||!file_span(quotes,text,n/2-128,n/2+128))goto fail;
 /* 在页面各区间分别寻找短字段行，避免开头的密集日志用尽全部引用空间。 */
 unsigned seen=0;
 for(size_t i=0;i<n;){
  const char *e=memchr(text+i,'\n',n-i);
  size_t end=e?(size_t)(e-text):n,len=end-i;
  unsigned bit=1u<<(unsigned)(i*4/n);
  if(!(seen&bit)&&len>=3&&len<=192&&(memchr(text+i,'=',len)||memchr(text+i,':',len))){
   if((i<n/2-128||end>n/2+128)&&!file_span(quotes,text,i,end))goto fail;
   seen|=bit;
  }
  i=end+1;
 }
 return quotes;
fail:
 json_object_put(quotes);return NULL;
}
static int retain_file_quotes(J *out,J *source){
 J *files=json_object_new_array();
 if(!files)return 0;
 size_t used=0;
 for(size_t i=0;i<json_object_array_length(source)&&json_object_array_length(files)<64;i++){
  J *row=json_object_array_get_idx(source,i);
  const char *raw=role(row,"tool")?gs_text(get(row,"content")):NULL;
  if(!raw||strlen(raw)<4096)continue;
  J *page=dunlin_json_parse(raw,strlen(raw)),*spans=file_interior(page);
  if(!spans){json_object_put(page);continue;}
  J *item=json_object_new_object();
  int ok=item&&gs_add(item,"source",json_object_new_uint64(i))&&
    gs_add(item,"path",json_object_get(get(page,"path")))&&gs_add(item,"offset",json_object_get(get(page,"offset")))&&
    gs_add(item,"sha256",json_object_get(get(page,"sha256")))&&gs_add(item,"spans",json_object_get(spans));
  json_object_put(page);json_object_put(spans);
  if(!ok){json_object_put(item);json_object_put(files);return 0;}
  size_t cost=bytes(item);
  if(cost>32768-used){json_object_put(item);break;}
  used+=cost;
  if(!gs_push(files,item)){json_object_put(files);return 0;}
 }
 if(!used){json_object_put(files);return 1;}
 return gs_add(out,"originalFileQuotations",files);
}
