/* Private macOS projection: model output is navigation, never factual source.
 * Every downstream quotation is copied from the compressed original source.
 * The caller retains source/reply; result is owned. No I/O or model calls. */
static J *gs_get(J *o,const char *key){J *v=NULL;if(o)json_object_object_get_ex(o,key,&v);return v;}
static const char *gs_text(J *o){
 if(!json_object_is_type(o,json_type_string))return NULL;
 const char *s=json_object_get_string(o);
 return s&&strlen(s)==(size_t)json_object_get_string_len(o)?s:NULL;
}
static int gs_derived(const char *s){
 return !strncmp(s,"Derived summary of earlier",26)||!strncmp(s,"Earlier conversation checkpoint",31);
}
static int gs_is_receipt(J *row){const char *r=gs_text(gs_get(row,"role"));return r&&!strcmp(r,"tool");}
static int gs_eligible(J *row,int receipts){
 const char *text=gs_text(gs_get(row,"content")),*r=gs_text(gs_get(row,"role"));
 return text&&*text&&!gs_derived(text)&&r&&(receipts?gs_is_receipt(row):(!strcmp(r,"user")||!strcmp(r,"assistant")));
}
static int gs_add(J *object,const char *key,J *value){
 if(value&&!json_object_object_add(object,key,value))return 1;
 json_object_put(value);return 0;
}
static J *gs_quote(J *source,size_t index,size_t first,size_t end){
 J *row=json_object_array_get_idx(source,index);const char *s=gs_text(gs_get(row,"content"));
 if(!s||first>end||end>strlen(s)||end-first>INT32_MAX)return NULL;
 char hash[65];dc_sha256(s,strlen(s),hash);
 J *q=json_object_new_object();
 if(!q||!gs_add(q,"source",json_object_new_uint64(index))||
    !gs_add(q,"sha256",json_object_new_string(hash))||
    !gs_add(q,"start",json_object_new_uint64(first))||!gs_add(q,"end",json_object_new_uint64(end))||
    !gs_add(q,"text",json_object_new_string_len(s+first,(int)(end-first)))){json_object_put(q);return NULL;}
 J *id=gs_get(row,"tool_call_id");
 if(id&&!gs_add(q,"toolCallId",json_object_get(id))){json_object_put(q);return NULL;}
 return q;
}
static int gs_push(J *array,J *value){
 if(value&&!json_object_array_add(array,value))return 1;
 json_object_put(value);return 0;
}
static int gs_token_byte(unsigned char c){
 return c>=128||(c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
     c=='_'||c=='.'||c=='/'||c=='\\'||c=='-'||c==':';
}
/* A label and a number somewhere in the same receipt are insufficient.
 * Match one field, including quoted JSON scalars and Chinese punctuation.
 * Iterate repeated labels without pairing across rows or object members. */
static const char *gs_horizontal(const char *s){
 while(*s==' '||*s=='\t')s++;
 return s;
}
static int gs_ground(J *source,int receipts,const char *label,const char *value,
                     size_t *index,size_t *first,size_t *end){
 size_t keylen=strlen(label),len=strlen(value);
 if(strpbrk(label,"\r\n")||strpbrk(value,"\r\n"))return 0;
 for(size_t i=0;i<json_object_array_length(source);i++){
  J *row=json_object_array_get_idx(source,i);if(!gs_eligible(row,receipts))continue;
  const char *text=gs_text(gs_get(row,"content"));
  for(const char *at=text;(at=strstr(at,label));at+=keylen){
   if(at!=text&&gs_token_byte((unsigned char)at[-1]))continue;
   const char *v=at+keylen;
   if(at!=text&&at[-1]=='"'&&*v=='"')v++;
   v=gs_horizontal(v);
   if(*v=='='||*v==':')v++;
   else if(!strncmp(v,"：",3))v+=3;
   else continue;
   v=gs_horizontal(v);
   int quoted=*v=='"';
   if(quoted)v++;
   if((size_t)(v-at)+len>512||strncmp(v,value,len))continue;
   const char *after=v+len;
   if(quoted){
    if(*after!='"')continue;
    after++;
   }else if(*after&&!strchr(" \t\r\n,;]}",*after)&&
            strncmp(after,"，",3)&&strncmp(after,"；",3)&&strncmp(after,"。",3))continue;
   size_t a=(size_t)(at-text),stop=(size_t)(after-text),n=strlen(text);
   size_t start=a>48?a-48:0;
   stop=n-stop>48?stop+48:n;
   while(start<a&&((unsigned char)text[start]&0xc0)==0x80)start++;
   while(stop<n&&((unsigned char)text[stop]&0xc0)==0x80)stop++;
   *index=i;*first=start;*end=stop;return 1;
  }
 }
 return 0;
}
/* Keep compact numeric source fields even when the auxiliary model omitted
 * them. Never reconstruct or normalize a value. Offsets address the original
 * receipt (including JSON escapes), not a decoded or reserialized copy. */
static int gs_preserve_numbers(J *source,J *quotes,int *omitted){
 size_t slots=8;
 for(size_t i=0;i<json_object_array_length(source);i++){
  J *row=json_object_array_get_idx(source,i);
  if(!gs_eligible(row,1))continue;
  const char *s=gs_text(gs_get(row,"content"));
  for(const char *p=s;*p;p++){
   size_t sep=(*p=='='||*p==':')?1:(!strncmp(p,"：",3)?3:0);
   if(!sep)continue;
   const char *left=p;
   while(left>s&&(left[-1]==' '||left[-1]=='\t'))left--;
   if(left>s&&left[-1]=='"')left--;
   const char *key=left;
   while(key>s&&((unsigned char)key[-1]>=128||strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_",key[-1])))key--;
   if(key==left||left-key>64)continue;
   const char *n=gs_horizontal(p+sep);
   int quoted=*n=='"';
   if(quoted)n++;
   if(*n=='+'||*n=='-')n++;
   size_t digits=strspn(n,"0123456789");
   if(!digits)continue;
   n+=digits;
   if(*n=='.'){
    digits=strspn(++n,"0123456789");
    if(!digits)continue;
    n+=digits;
   }
   if(quoted){if(*n!='"')continue;n++;}
   if(n-key>128||(*n&&!strchr("\r\n,;}]\"",*n)&&strncmp(n,"\\n",2)&&strncmp(n,"\\r",2)))continue;
   if(key>s&&key[-1]=='"')key--;
   size_t a=(size_t)(key-s),b=(size_t)(n-s);
   int covered=0;
   for(size_t j=0;j<json_object_array_length(quotes);j++){
    J *q=json_object_array_get_idx(quotes,j);
    if(json_object_get_uint64(gs_get(q,"source"))==i&&json_object_get_uint64(gs_get(q,"start"))<=a&&
       json_object_get_uint64(gs_get(q,"end"))>=b){covered=1;break;}
   }
   if(covered)continue;
   if(!slots){*omitted=1;return 1;}
   if(!gs_push(quotes,gs_quote(source,i,a,b)))return 0;
   slots--;
  }
 }
 return 1;
}
static char *grounded_summary(J *source,const char *reply,unsigned *kept,unsigned *dropped,int *fallback){
 *kept=*dropped=0;*fallback=0;
 int receipts=0;for(size_t i=0;i<json_object_array_length(source);i++)if(gs_is_receipt(json_object_array_get_idx(source,i)))receipts=1;
 J *parsed=reply?dunlin_json_parse(reply,strlen(reply)):NULL,*facts=gs_get(parsed,"facts");
 J *out=json_object_new_object(),*navigation=json_object_new_array(),*quotes=json_object_new_array();
 if(!out||!navigation||!quotes)goto fail;
 int schema=json_object_is_type(parsed,json_type_object)&&json_object_object_length(parsed)==1&&json_object_is_type(facts,json_type_array);
 /* Extra fields make the whole response unavailable, not partially trusted. */
 if(schema)for(size_t i=0;i<json_object_array_length(facts);i++){
  J *item=json_object_array_get_idx(facts,i);
  if(!json_object_is_type(item,json_type_object)||json_object_object_length(item)!=2||
     !gs_text(gs_get(item,"label"))||!gs_text(gs_get(item,"value"))){schema=0;break;}
 }
 if(!schema){*dropped=json_object_is_type(facts,json_type_array)?(unsigned)json_object_array_length(facts):1;}
 else for(size_t i=0;i<json_object_array_length(facts);i++){
  J *item=json_object_array_get_idx(facts,i);const char *label=gs_text(gs_get(item,"label")),*value=gs_text(gs_get(item,"value"));
  size_t index,start,end;
  if(!*label||!*value||strlen(label)>256||strlen(value)>1024||*kept>=8||
     !gs_ground(source,receipts,label,value,&index,&start,&end)){(*dropped)++;continue;}
  J *nav=json_object_new_object();
  if(!nav||!gs_add(nav,"label",json_object_new_string(label))||!gs_add(nav,"source",json_object_new_uint64(index))){json_object_put(nav);goto fail;}
  if(!gs_push(navigation,nav)||!gs_push(quotes,gs_quote(source,index,start,end)))goto fail;
  (*kept)++;
 }
 if(!*kept){
  *fallback=1;
  /* Deterministic head/tail source bytes, not the rejected model text. */
  unsigned rows=0;
  for(size_t i=0;i<json_object_array_length(source)&&rows<4;i++){
   J *row=json_object_array_get_idx(source,i);if(!gs_eligible(row,receipts))continue;
   const char *s=gs_text(gs_get(row,"content"));size_t n=strlen(s);dc_context_excerpt part;
   dc_context_excerpt_status status=dc_context_excerpt_v1(s,n,128,16,NULL,NULL,&part);
   if(status!=DC_CONTEXT_EXCERPT_COMPLETE&&status!=DC_CONTEXT_EXCERPT_CLIPPED)goto fail;
   if(!gs_push(quotes,gs_quote(source,i,0,part.head_length)))goto fail;
   if(part.tail_start<n&&!gs_push(quotes,gs_quote(source,i,part.tail_start,n)))goto fail;
   rows++;
  }
 }
 int omitted=0;
 if(receipts&&!gs_preserve_numbers(source,quotes,&omitted))goto fail;
 if(omitted&&!gs_add(out,"numericQuoteLimitReached",json_object_new_boolean(1)))goto fail;
 if(!gs_add(out,"navigationOnly",json_object_new_boolean(1))||!gs_add(out,"kept",json_object_new_int64(*kept))||
    !gs_add(out,"dropped",json_object_new_int64(*dropped))||!gs_add(out,"fallback",json_object_new_string(*fallback?"deterministic_truncation":"none"))||
    !gs_add(out,"authority",json_object_new_string("Only originalSourceQuotations are factual sources; navigation labels are not facts or permission.")))goto fail;
 if(!gs_add(out,"navigation",json_object_get(navigation))||!gs_add(out,"originalSourceQuotations",json_object_get(quotes)))goto fail;
 const char *encoded=json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN);char *result=encoded?strdup(encoded):NULL;
 json_object_put(out);json_object_put(navigation);json_object_put(quotes);json_object_put(parsed);return result;
fail:
 json_object_put(out);json_object_put(navigation);json_object_put(quotes);json_object_put(parsed);return NULL;
}
