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
 return !strncmp(s,"Prior derived checkpoint;",25)||!strncmp(s,"Derived summary of earlier",26)||!strncmp(s,"Earlier conversation checkpoint",31);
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
/* Match raw receipt offsets without decoding the JSON. Numbered lines
 * end at a closing delimiter. A file fragment may end its first field
 * at an encoded line break. Do not accept a literal backslash or a prefix. */
static int gs_read_line_end(const char *text,const char *at,const char *after){
 static const char field[]=",\"text\":\"";
 static const char prefix[]="{\"number\":";
 int closed=after[0]=='"'&&after[1]=='}';
 if(!closed&&strncmp(after,"\\n",2)&&strncmp(after,"\\r\\n",4))return 0;
 if((size_t)(at-text)<sizeof field-1||
    memchr(at,'\\',(size_t)(after-at))||memchr(at,'"',(size_t)(after-at)))return 0;
 const char *key=at-(sizeof field-1);
 if(memcmp(key,field,sizeof field-1))return 0;
 if(!closed){
  static const char digest[]=",\"sha256\":\"";
  if((size_t)(key-text)<sizeof digest-1+65||key[-1]!='"')return 0;
  const char *hash=key-65;
  return !memcmp(hash-(sizeof digest-1),digest,sizeof digest-1)&&
         strspn(hash,"0123456789abcdef")==64;
 }
 const char *number=key;
 while(number>text&&number[-1]>='0'&&number[-1]<='9')number--;
 return number<key&&*number!='0'&&(size_t)(number-text)>=sizeof prefix-1&&
        !memcmp(number-(sizeof prefix-1),prefix,sizeof prefix-1);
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
            strncmp(after,"，",3)&&strncmp(after,"；",3)&&strncmp(after,"。",3)&&
            !(receipts&&gs_read_line_end(text,at,after)))continue;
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
static int gs_preserve_numbers(J *source,J *quotes,int *omitted,int receipts){
 size_t slots=8;
 for(size_t i=0;i<json_object_array_length(source);i++){
  J *row=json_object_array_get_idx(source,i);
  if(!gs_eligible(row,receipts))continue;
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
/* 首尾可能与已核实的标签引用重叠。只合并同一原文的相交区间，始终从
 * 原回执重取并计算偏移和摘要，不能用模型文字拼接；不跨越未引用的空隙。 */
static int gs_receipt_edge(J *source,J *quotes,size_t index,size_t first,size_t end){
 for(size_t i=0;i<json_object_array_length(quotes);i++){
  J *old=json_object_array_get_idx(quotes,i);
  if(json_object_get_uint64(gs_get(old,"source"))!=index)continue;
  size_t a=json_object_get_uint64(gs_get(old,"start")),b=json_object_get_uint64(gs_get(old,"end"));
  if(end<a||first>b)continue;
  if(first>=a&&end<=b)return 1;
  J *merged=gs_quote(source,index,first<a?first:a,end>b?end:b);
  if(!merged)return 0;
  if(!json_object_array_put_idx(quotes,i,merged))return 1;
  json_object_put(merged);return 0;
 }
 return gs_push(quotes,gs_quote(source,index,first,end));
}
static int gs_receipt_deterministic_quotes(J *source,J *quotes){
 enum { max_rows=32, edge=192, steps=32, budget=8192 };
 size_t eligible=0;
 for(size_t i=0;i<json_object_array_length(source);i++)
  if(gs_eligible(json_object_array_get_idx(source,i),1))eligible++;
 if(!eligible)return 1;
 size_t used=0,taken=0,ordinal=0,selected=0;
 for(size_t i=0;i<json_object_array_length(source)&&taken<max_rows;i++){
  J *row=json_object_array_get_idx(source,i);
  if(!gs_eligible(row,1))continue;
  size_t order=ordinal++;
  if(eligible>max_rows){
   if(selected>=max_rows)break;
   size_t expected=(selected*(eligible-1))/(max_rows-1);
   if(order!=expected)continue;
   selected++;
  }
  const char *text=gs_text(gs_get(row,"content"));
  if(!text)continue;
  size_t length=strlen(text);
  dc_context_excerpt part;
  dc_context_excerpt_status status=dc_context_excerpt_v1(text,length,edge,steps,NULL,NULL,&part);
  if(status!=DC_CONTEXT_EXCERPT_COMPLETE&&status!=DC_CONTEXT_EXCERPT_CLIPPED)return 0;
  size_t cost=part.head_length+(part.tail_start<length?length-part.tail_start:0);
  if(used+cost>budget)continue;
  if(!gs_receipt_edge(source,quotes,i,0,part.head_length))return 0;
  if(part.tail_start<length&&!gs_receipt_edge(source,quotes,i,part.tail_start,length))return 0;
  used+=cost;taken++;
 }
 return 1;
}
static int gs_ci_has(const char *s,size_t n,const char *needle){
 size_t m=strlen(needle);if(!m||m>n)return 0;
 for(size_t i=0;i+m<=n;i++){
  size_t j=0;while(j<m){char a=s[i+j];if(a>='A'&&a<='Z')a=(char)(a+32);if(a!=needle[j])break;j++;}
  if(j==m)return 1;
 }
 return 0;
}
static int gs_has_bytes(const char *s,size_t n,const char *needle){
 size_t m=strlen(needle);if(!m||m>n)return 0;
 for(size_t i=0;i+m<=n;i++)if(!memcmp(s+i,needle,m))return 1;
 return 0;
}
static int gs_segment_score(const char *s,size_t n){
 int digits=0,symbol=0,terms=0;
 for(size_t i=0;i<n;i++){
  unsigned char c=(unsigned char)s[i];
  if(c>='0'&&c<='9')digits=1;
  if(c=='/'||c=='\\'||c=='_'||c=='.'||c=='='||c==':')symbol=1;
 }
 static const char *const en[]={"never","not","cannot","don't","only","must","if","unless",
     "correction","instead","actually","forbid","forbidden",NULL};
 static const char *const zh[]={"不要","不能","禁止","不允许","不得","除非","只有","仅当",
     "如果","改为","更正","纠正",NULL};
 for(size_t i=0;en[i]&&!terms;i++)if(gs_ci_has(s,n,en[i]))terms=1;
 for(size_t i=0;zh[i]&&!terms;i++)if(gs_has_bytes(s,n,zh[i]))terms=1;
 if(digits&&symbol)return terms?8:5;
 return (digits?2:0)+(symbol?2:0)+(terms?4:0);
}
static int gs_abbreviation_before(const char *s,size_t begin,size_t dot){
 size_t start=dot;
 while(start>begin){
  char c=s[start-1];
  if((c>='A'&&c<='Z')||(c>='a'&&c<='z'))start--;
  else break;
 }
 size_t length=dot-start;
 if(!length||length>4)return 0;
 static const char *const forms[]={"dr","mr","mrs","ms","prof","sr","jr","st","vs",NULL};
 for(size_t i=0;forms[i];i++){
  if(strlen(forms[i])!=length)continue;
  size_t j=0;for(;j<length;j++){
   char c=s[start+j];if(c>='A'&&c<='Z')c=(char)(c+32);
   if(c!=forms[i][j])break;
  }
  if(j==length)return 1;
 }
 return 0;
}
static int gs_next_segment(const char *s,size_t n,size_t *cursor,size_t *start,size_t *end){
 size_t i=*cursor;
 while(i<n&&(s[i]==' '||s[i]=='\t'||s[i]=='\r'||s[i]=='\n'))i++;
 if(i>=n)return 0;
 size_t a=i;
 while(i<n){
  unsigned char c=(unsigned char)s[i];
  if(c=='\n'){i++;break;}
  if(c=='.'&&(i+1==n||s[i+1]==' '||s[i+1]=='\n'||s[i+1]=='\r')&&
     !gs_abbreviation_before(s,a,i)){i++;break;}
  if(c==';'){i++;break;}
  if(i+3<=n&&c==0xe3&&(unsigned char)s[i+1]==0x80&&(unsigned char)s[i+2]==0x82){i+=3;break;}
  if(i+3<=n&&c==0xef&&(unsigned char)s[i+1]==0xbc&&
     ((unsigned char)s[i+2]==0x81||(unsigned char)s[i+2]==0x9f||(unsigned char)s[i+2]==0x9b)){i+=3;break;}
  i++;
 }
 size_t b=i;
 while(b>a&&(s[b-1]==' '||s[b-1]=='\t'||s[b-1]=='\r'||s[b-1]=='\n'))b--;
 *start=a;*end=b;*cursor=i;return b>a;
}
static size_t gs_utf8_prefix(const char *s,size_t n,size_t limit){
 if(n<=limit)return n;
 size_t p=limit;
 while(p>0&&((unsigned char)s[p]&0xc0)==0x80)p--;
 return p;
}
static size_t gs_utf8_tail_start(const char *s,size_t n,size_t limit){
 if(n<=limit)return 0;
 size_t p=n-limit;
 while(p<n&&((unsigned char)s[p]&0xc0)==0x80)p++;
 return p;
}
static int gs_add_exact_quote(J *source,J *quotes,size_t row,size_t start,size_t end,size_t *used,size_t budget){
 if(start>=end)return 1;
 J *item=json_object_array_get_idx(source,row);
 const char *text=gs_text(gs_get(item,"content"));
 if(!text)return 0;
 const char *fragment=text+start;size_t length=end-start;
 for(size_t i=0;i<json_object_array_length(quotes);i++){
  const char *seen=gs_text(gs_get(json_object_array_get_idx(quotes,i),"text"));
  if(seen&&strlen(seen)==length&&!memcmp(seen,fragment,length))return 1;
 }
 if(*used+length>budget)return 1;
 if(!gs_push(quotes,gs_quote(source,row,start,end)))return 0;
 *used+=length;return 1;
}
static int gs_conversation_deterministic_quotes(J *source,J *quotes){
 enum { max_rows=64, head=256, tail=64, budget=8192, segment_cap=512 };
 size_t eligible=0;
 for(size_t i=0;i<json_object_array_length(source);i++)
  if(gs_eligible(json_object_array_get_idx(source,i),0))eligible++;
 if(!eligible)return 1;
 size_t used=0,ordinal=0,selected=0;
 for(size_t i=0;i<json_object_array_length(source);i++){
  J *row=json_object_array_get_idx(source,i);
  if(!gs_eligible(row,0))continue;
  size_t order=ordinal++;
  if(eligible>max_rows){
   if(selected>=max_rows)break;
   size_t expected=(selected*(eligible-1))/(max_rows-1);
   if(order!=expected)continue;
   selected++;
  }
  const char *text=gs_text(gs_get(row,"content"));if(!text)continue;
  size_t length=strlen(text),cursor=0,a=0,b=0;
  if(!gs_next_segment(text,length,&cursor,&a,&b))continue;
  if(b-a<=head){
   if(!gs_add_exact_quote(source,quotes,i,a,b,&used,budget))return 0;
  }else{
   size_t prefix=gs_utf8_prefix(text+a,b-a,head);
   if(!gs_add_exact_quote(source,quotes,i,a,a+prefix,&used,budget))return 0;
   size_t tail_start=gs_utf8_tail_start(text+a,b-a,tail);
   if(tail_start>prefix&&!gs_add_exact_quote(source,quotes,i,a+tail_start,b,&used,budget))return 0;
  }
 }
 /* 再补充各轮后段包含重要标识/条件/纠正的句子；相同填充句只保留一次。 */
 ordinal=0;
 for(size_t i=0;i<json_object_array_length(source);i++){
  J *row=json_object_array_get_idx(source,i);
  if(!gs_eligible(row,0))continue;
  (void)ordinal++;
  const char *text=gs_text(gs_get(row,"content"));if(!text)continue;
  size_t length=strlen(text),cursor=0,a=0,b=0;
  while(gs_next_segment(text,length,&cursor,&a,&b)){
   if(b-a>segment_cap)continue;
   if(gs_segment_score(text+a,b-a)<2)continue;
   if(!gs_add_exact_quote(source,quotes,i,a,b,&used,budget))return 0;
  }
 }
 return 1;
}
static int gs_deterministic_quotes(J *source,J *quotes,int receipts){
 return receipts?gs_receipt_deterministic_quotes(source,quotes):
                  gs_conversation_deterministic_quotes(source,quotes);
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
 if(!*kept)*fallback=1;
 /* 即使模型只保留少量事实，也附带确定性的来源区间首尾原文，
  * 避免未命中模型注意力的中段信息在压缩后完全消失。 */
 if(!gs_deterministic_quotes(source,quotes,receipts))goto fail;
 int omitted=0;
 if(!gs_preserve_numbers(source,quotes,&omitted,receipts))goto fail;
 if(omitted&&!gs_add(out,"numericQuoteLimitReached",json_object_new_boolean(1)))goto fail;
 if(!gs_add(out,"navigationOnly",json_object_new_boolean(1))||!gs_add(out,"kept",json_object_new_int64(*kept))||
    !gs_add(out,"dropped",json_object_new_int64(*dropped))||!gs_add(out,"fallback",json_object_new_string(*fallback?"deterministic_truncation":"none"))||
    !gs_add(out,"authority",json_object_new_string("Quotes only. Labels are not facts or permission.")))goto fail;
 if(!gs_add(out,"navigation",json_object_get(navigation))||!gs_add(out,"originalSourceQuotations",json_object_get(quotes)))goto fail;
 const char *encoded=json_object_to_json_string_ext(out,JSON_C_TO_STRING_PLAIN);char *result=encoded?strdup(encoded):NULL;
 json_object_put(out);json_object_put(navigation);json_object_put(quotes);json_object_put(parsed);return result;
fail:
 json_object_put(out);json_object_put(navigation);json_object_put(quotes);json_object_put(parsed);return NULL;
}
