#include <ctype.h>
#include <strings.h>
/* 只复制完整的短行，拒绝携带凭据、默认值和函数体。未知代码宁可漏收。 */
static int memory_private(const char *s){
 const char *keys[]={"password","passwd","secret","token","api_key","apikey","api-key","authorization","bearer ","private key","cookie","sk-","密码","密钥","令牌","://"};
 for(;*s;s++)for(size_t i=0;i<sizeof keys/sizeof *keys;i++)
  if(!strncasecmp(s,keys[i],strlen(keys[i])))return 1;
 return 0;
}
static void memory_line(char *out,const char *s){
 size_t n=strlen(out),len=strlen(s);
 if(len&&n+len+2<=4096){if(n)out[n++]='\n';memcpy(out+n,s,len+1);}
}
static int memory_code_path(const char *path){
 const char *ext=strrchr(path,'.');
 const char *known[]={".c",".h",".cc",".cpp",".hpp",".m",".mm",".swift",".js",".jsx",".ts",".tsx",".go",".rs",".py",".java",".kt",".cs",".sh",".sql",".pl",".rb"};
 if(ext)for(size_t i=0;i<sizeof known/sizeof *known;i++)if(!strcasecmp(ext,known[i]))return 1;
 return 0;
}
static int memory_document_path(const char *path){
 const char *ext=path?strrchr(path,'.'):NULL;
 return ext&&(!strcasecmp(ext,".md")||!strcasecmp(ext,".txt")||!strcasecmp(ext,".rst")||
              !strcasecmp(ext,".markdown"));
}
/* 只摘录字面依赖名称，带宏、路径穿越、表达式或尾随注释的语句不推断。 */
static int memory_dependency(char *out,const char *s){
 const char *p=NULL;
 size_t n=0;
 if(!strncmp(s,"#include",8)){
  p=s+8;p+=strspn(p," \t");
  if(*p!='"'&&*p!='<')return 0;
  char stop=*p++=='"'?'"':'>';
  n=strspn(p,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./-");
  if(!n||p[n]!=stop||p[n+1]||*p=='/'||strstr(p,".."))return 0;
 }else if(!strncmp(s,"import ",7)||!strncmp(s,"from ",5)){
  p=s+(*s=='i'?7:5);
  n=strspn(p,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.");
  if(!n||(*s=='i'&&p[n])||(*s=='f'&&strncmp(p+n," import ",8)))return 0;
 }else return 0;
 if(n>192)return 0;
 char entry[224];
 snprintf(entry,sizeof entry,"dependency: %.*s",(int)n,p);
 memory_line(out,entry);
 return 1;
}
static int memory_doc_comment(const char *doc){
 if(!*doc||strpbrk(doc,"{};=\"'`"))return 0;
 const char *ret=strstr(doc,"return ");
 if(ret&&(ret==doc||ret[-1]!='@'||strstr(ret+7,"return ")))return 0;
 if(!strpbrk(doc,"()"))return 1;
 /* 调用示例只允许函数名和形参列表，不保留常量、求值表达式或嵌套调用。 */
 const char *usage=strstr(doc,"调用方式");
 if(!usage)return 0;
 const char *p=usage+strlen("调用方式");
 p+=strspn(p," \t:");
 if(!strncmp(p,"：",3))p+=3;
 p+=strspn(p," \t");
 for(int first=1;;first=0){
  if(!isalpha((unsigned char)*p)&&*p!='_')return 0;
  while(isalnum((unsigned char)*p)||*p=='_')p++;
  p+=strspn(p," \t");
  if(first){if(*p!='(')return 0;}
  else if(*p!=',')return *p==')'&&!p[1];
  p++;p+=strspn(p," \t");
  if(first&&*p==')')return !p[1];
 }
}
/* 围栏可嵌入另一种符号或更短的围栏。只有同类且不短于起始标记才结束。 */
typedef struct { char marker; size_t width; } memory_fence;
static int memory_fence_line(memory_fence *state,const char *line,size_t length){
 if(length<3||(*line!='`'&&*line!='~'))return 0;
 size_t n=1;
 while(n<length&&line[n]==*line)n++;
 if(n<3)return 0;
 if(!state->marker){*state=(memory_fence){*line,n};return 1;}
 if(state->marker==*line&&n>=state->width){
  while(n<length&&isspace((unsigned char)line[n]))n++;
  if(n==length)*state=(memory_fence){0};
 }
 return 1;
}
/* 保留短摘录作为索引。文档正文仍由已提交的读取回执持有，在检索时寻找
 * 关键词所在的自然语言行。绝不将围栏、凭据行或长代码段作为全文匹配返回。 */
static int memory_document_hit(const char *text,const char *term,char hit[513]){
 memory_fence fence={0};
 size_t length=strlen(term);
 if(!length||length>512||strpbrk(term,"\r\n"))return 0;
 while(text&&*text){
  text+=strspn(text," \t\r");
  size_t n=strcspn(text,"\n");
  const char *line=text;
  text+=n+(text[n]!=0);
  if(memory_fence_line(&fence,line,n)||fence.marker||n<length||n>32768)continue;
  const char *at=NULL;
  for(size_t i=0;i<=n-length;i++)
   if(!strncasecmp(line+i,term,length)){at=line+i;break;}
  if(!at)continue;
  char *copy=strndup(line,n);
  if(!copy)return 0;
  int valid=!memory_private(copy)&&!strpbrk(copy,"{};=`<>\\()$")&&
    strncmp(copy,"import ",7)&&strncmp(copy,"#include",8)&&strncmp(copy,"return ",7);
  free(copy);
  if(!valid)continue;
  size_t left=(512-length)/2;
  size_t start=(size_t)(at-line)>left?(size_t)(at-line)-left:0;
  size_t end=n-start>512?start+512:n;
  while(start<end&&((unsigned char)line[start]&192)==128)start++;
  while(end<n&&end>start&&((unsigned char)line[end]&192)==128)end--;
  memcpy(hit,line+start,end-start);hit[end-start]=0;
  return end>start;
 }
 return 0;
}
/* 只对可见对话按完整短句建索引。先整行排除敏感内容，避免在句号处把凭据
 * 标签与值拆开。文件回执、围栏和超出摘录预算的长串不走这条路径。 */
static void memory_paragraph(char *out,const char *start,size_t n){
 char text[4096];
 if(n>=sizeof text)return;
 memcpy(text,start,n);text[n]=0;
 if(memory_private(text)||strpbrk(text,"{};=`<>\\()$")||strstr(text,"import ")||
    strstr(text,"#include")||strstr(text,"return "))return;
 size_t begin=0;
 for(size_t i=0;i<n;){
  size_t end;
  if((text[i]=='.'||text[i]=='?'||text[i]=='!')&&
     (i+1==n||isspace((unsigned char)text[i+1])))end=i+1;
  else if(n-i>=3&&(!memcmp(text+i,"。",3)||!memcmp(text+i,"！",3)||!memcmp(text+i,"？",3)))end=i+3;
  else{i++;continue;}
  if(end-begin<384){
   char saved=text[end];text[end]=0;
   memory_line(out,text+begin);
   text[end]=saved;
  }
  begin=i=end+strspn(text+end," \t\r");
 }
 /* 用户常以换行或消息结尾代替句号。只接受有前句边界的短尾句。 */
 while(n>begin&&isspace((unsigned char)text[n-1]))text[--n]=0;
 if(begin&&n-begin<384)memory_line(out,text+begin);
}
static char *dc_memory_extract(const char *text){
 char *out=calloc(4096,1);
 if(!out||!text)return out;
 const char *p=text+strspn(text," \n\t\r");
 J *obj=NULL;
 int code=0;
 memory_fence fence={0};
 if(*p=='{'||*p=='['){
  obj=dunlin_json_parse(p,strlen(p));
  const char *path=str(obj,"path");
  if(!path||strlen(path)>320||memory_private(path)||strpbrk(path,"\r\n")||strstr(path,".env"))goto done;
  memory_line(out,path);
  code=memory_code_path(path);
  p=str(obj,"content");
  if(!p)p=str(obj,"text");
  if(!p||(!code&&!memory_document_path(path)))goto done;
 }
 char doc[384]={0};
 while(*p&&strlen(out)<4050){
  p+=strspn(p," \t");
  size_t n=strcspn(p,"\n");
  const char *start=p;p+=n+(p[n]!=0);
  if(memory_fence_line(&fence,start,n)){doc[0]=0;continue;}
  if(n>=384){
   doc[0]=0;
   if(code||fence.marker)continue;
   if(!obj&&n<4096){memory_paragraph(out,start,n);continue;}
   /* 文档或超长输入只取完整首句，文档的其余内容由检索时核验过的回执提供。 */
   size_t stop=0;
   for(size_t j=0;j<380;j++){
    if(start[j]=='.'&&start[j+1]==' '){stop=j+1;break;}
    if(!memcmp(start+j,"。",3)){stop=j+3;break;}
   }
   if(!stop)continue;
   n=stop;
  }
  char line[384];memcpy(line,start,n);line[n]=0;
  char *s=line+strspn(line," \t");
  size_t len=strlen(s);
  while(len&&isspace((unsigned char)s[len-1]))s[--len]=0;
  if(!len||memory_private(s)){doc[0]=0;continue;}
  if(code&&memory_dependency(out,s)){doc[0]=0;continue;}
  if(!strncmp(s,"///",3)||!strncmp(s,"/**",3)||!strncmp(s,"// ",3)||!strncmp(s,"# ",2)){
   if(code||fence.marker){
    if(code&&memory_doc_comment(s)&&(strstr(s,"用途")||strstr(s,"依赖")||strstr(s,"约束")||
       strstr(s,"调用方式")||strstr(s,"@param ")||strstr(s,"@return ")||strstr(s,"@brief "))){
     memory_line(out,s);doc[0]=0;
    }else snprintf(doc,sizeof doc,"%s",s);
    continue;
   }
  }
  char *open=strchr(s,'('),*end=open?strchr(open,')'):NULL;
  /* 仅在代码文件和代码围栏内合并跨行声明，遇到函数体即停止。 */
  if((code||fence.marker)&&open&&!end){
   while(*p&&!end&&!strpbrk(s,"{};=")){
    size_t m=strcspn(p,"\n"),used=strlen(line);
    if(m>=sizeof line-used-1)break;
    line[used]=' ';
    memcpy(line+used+1,p,m);
    line[used+1+m]=0;
    p+=m+(p[m]!=0);
    end=strchr(open,')');
   }
   if(memory_private(s)){doc[0]=0;continue;}
  }
  if(open&&end){
   char *body=strpbrk(end+1,"{;:");
   if(body)*body=0;
   if(open>s&&!strchr(" \t",open[-1])&&strpbrk(s," \t*")&&strcspn(s," \t*")<(size_t)(open-s)&&
      !strpbrk(s,"=\"'{};[]!+/%")&&strncmp(s,"return ",7)&&strncmp(s,"if ",3)&&
      strncmp(s,"for ",4)&&strncmp(s,"while ",6)&&strncmp(s,"switch ",7)&&strncmp(s,"guard ",6)){
    if(memory_doc_comment(doc))memory_line(out,doc);
    memory_line(out,s);
   }
  }else if(!code&&!fence.marker&&!strpbrk(s,"{};=`<>\\()$")&&strncmp(s,"import ",7)&&strncmp(s,"#include",8)&&strncmp(s,"return ",7)){
   memory_line(out,s);
  }
  doc[0]=0;
 }
done:
 json_object_put(obj);
 return out;
}
