#include "macos_docker_query.h"

typedef enum { assisted_local, assisted_session, assisted_ssh } assisted_scope;

/* 远端路径不交给本机 realpath。目录创建只接受明确的数据区子路径，
 * 避免跟随 cd、环境变量或选项切换写入目标。 */
static int assisted_data_path(const char *word){
 const char *roots[]={"/home/","/Users/","/srv/","/tmp/","/var/tmp/"};
 for(size_t i=0;i<sizeof roots/sizeof *roots;i++){
  size_t n=strlen(roots[i]);
  if(strncmp(word,roots[i],n))continue;
  const char *relative=word+n;
  if(!strncmp(roots[i],"/home/",6)||!strcmp(roots[i],"/Users/")){
   if(!strchr(relative,'/'))return 0;
  }
  return path_ok(relative,0)&&!strstr(word,"/.")&&!strpbrk(word,"*?[]{}~\n\r")&&
      !credential_path(word)&&!git_control_path(word);
 }
 return 0;
}

static int assisted_ssh_query(J *words){
 size_t n=json_object_array_length(words);
 const char *program=probe_arg(words,0),*first=n>1?probe_arg(words,1):"";
 const char *second=n>2?probe_arg(words,2):"";
 if(!strcmp(program,"command"))
  return n==3&&!strcmp(first,"-v")&&*second&&*second!='-'&&
   strspn(second,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")==strlen(second);
 if(strcmp(program,"docker")&&strcmp(program,"/usr/bin/docker"))return 0;
 if(dc_docker_query(words,1))return 1;
 return !strcmp(first,"compose")&&!strcmp(second,"config")&&n==4&&!strcmp(probe_arg(words,3),"--services");
}

/* 按工具效果约束参数。持久会话和远程命令共用文本、元数据和管道规则，
 * 不把本机隔离执行器可运行的脚本、安装或覆盖操作推给远端。 */
static int assisted_observation(const char *leaf,J *words,assisted_scope scope,int piped){
 size_t n=json_object_array_length(words);
 /* 过滤器只消费输入流。其他查询只能作为管道首段，防止把写入器当成过滤器。 */
 static const struct {const char *program,*flags;int filter;} reads[]={
  {"wc","clwmL",1},{"grep","EFivnchqsxw",1},{"cat","benstuv",1},{"head","cnqv",1},
  {"tail","cnqv",1},{"cut","bcdfsv",1},{"tr","cdst",1},
  {"stat","Lft",0},{"id","ugGnrz",0},{"shasum","a",0},{"sha256sum","bt",0},
  {"sha512sum","bt",0},{"md5sum","bt",0},{"cksum","",0},{"cmp","sl",0},
  {"basename","",0},{"dirname","",0},{"realpath","emqs",0},{"which","a",0},
  {"ls","lahsdFirtun0123456789",0},{"du","ahsd0123456789",0},{"pwd","LP",0},
  {"uname","amsnriv",0},{"whoami","",0},{"df","ahi",0},{"uptime","",0},
  {"echo","n",0},{"true","",0},{"false","",0}
 };
 for(size_t i=0;i<sizeof reads/sizeof *reads;i++){
  if(strcmp(leaf,reads[i].program))continue;
  if(piped&&!reads[i].filter)return 0;
  if(scope==assisted_local)return 1;
  for(size_t j=1;j<n;j++){
   const char *word=probe_arg(words,j);
   if(word[0]!='-'||!word[1]||!strcmp(word,"--"))continue;
   if(scope==assisted_ssh&&!strcmp(leaf,"ls")&&!strcmp(word,"--time-style=long-iso"))continue;
   if(strspn(word+1,reads[i].flags)!=strlen(word+1))return 0;
  }
  return 1;
 }
 if(piped)return scope==assisted_local&&!strcmp(leaf,"uniq");
 if(!strcmp(leaf,"hostname")||!strcmp(leaf,"date"))return n==1||(scope==assisted_local&&!strcmp(leaf,"date"));
 if(scope==assisted_local&&(!strcmp(leaf,"printf")||!strcmp(leaf,"test")))return 1;
 if(!strcmp(leaf,"printf")){
  const char *format=n>1?probe_arg(words,1):"";
  return (n==2&&*format&&*format!='-'&&!strpbrk(format,"%\\"))||
         (n==3&&!strcmp(format,"%s"));
 }
 if(!strcmp(leaf,"test")){
  const char *op=n==3?probe_arg(words,1):"";
  return op[0]=='-'&&op[1]&&!op[2]&&strchr("efdrwxsz",op[1])&&*probe_arg(words,2)!='-';
 }
 return 0;
}

/* 仅允许系统 Base64 读取工作区路径并写入工作区。私有副本沿用原有路径映射。 */
static int assisted_base64(J *words,const char *root){
 if(!root||json_object_array_length(words)!=5||
    strcmp(probe_arg(words,1),"-i")||strcmp(probe_arg(words,3),"-o"))return 0;
 size_t n=strlen(root);
 for(size_t i=2;i<=4;i+=2){
  const char *path=probe_arg(words,i);
  if(*path=='/'){
   if(strncmp(path,root,n)||path[n]!='/')return 0;
   path+=n+1;
  }else if(!strncmp(path,"./",2))path+=2;
  if(!path_ok(path,0)||*path=='-'||credential_path(path)||git_control_path(path))return 0;
 }
 return 1;
}

/* Approval only. Never execute the parser's copy or downgrade an effect to a
 * read. Remote shells and persistent sessions have no fresh local sandbox. */
static int assisted_words(J *words,assisted_scope restricted,const char *root,int piped,int *creates){
 if(!json_object_is_type(words,json_type_array)||!json_object_array_length(words))return 0;
 const char *program=probe_arg(words,0);
 if(!program||!*program)return 0;
 size_t count=json_object_array_length(words);
 if(!piped&&restricted==assisted_ssh){
  if(!strcmp(program,"cd"))return count==2&&assisted_data_path(probe_arg(words,1));
  if(assisted_ssh_query(words))return 1;
 }
 const char *leaf=strrchr(program,'/');
 if(leaf&&strncmp(program,"/bin/",5)&&strncmp(program,"/usr/bin/",9))return 0;
 if(leaf&&strchr(program+(program[1]=='b'?5:9),'/'))return 0;
 leaf=leaf?leaf+1:program;
 int directory=!piped&&restricted==assisted_ssh&&!strcmp(leaf,"mkdir");
 if(directory){
  size_t start=count>1&&!strcmp(probe_arg(words,1),"-p")?2:1;
  if(start==count)return 0;
  for(size_t i=start;i<count;i++)if(!assisted_data_path(probe_arg(words,i)))return 0;
  if(creates)*creates=1;
  return 1;
 }
 int known=assisted_observation(leaf,words,restricted,piped);
 if(!known&&!restricted&&!piped){
  static const char *const local[]={
   "git","rg","sed","awk","sort","uniq","diff","file","find","mkdir","touch","cp","mv","rm",
   "rmdir","make","cmake","ninja","swift","swiftc","clang","cc","gcc","xcodebuild","go",
   "cargo","npm","npx","pnpm","yarn","python","python3","pytest","ruby","java","javac",
   "curl","tar","zip","unzip","cd","tee","jq"
  };
  for(size_t i=0;i<sizeof local/sizeof *local;i++)if(!strcmp(leaf,local[i]))known=1;
 }
 if(!known)return 0;
 for(size_t i=1;i<json_object_array_length(words);i++){
  const char *word=probe_arg(words,i);
  if(!word||credential_path(word)||git_control_path(word)||strstr(word,"../")||!strcmp(word,"..")||strstr(word,"/.."))return 0;
  if(!restricted&&(!strcmp(leaf,"rm")||!strcmp(leaf,"rmdir"))&&
     (!strcmp(word,".")||!strcmp(word,"./")||!strcmp(word,"*")||
      (root&&!strncmp(word,root,strlen(root))&&(!word[strlen(root)]||!strcmp(word+strlen(root),"/")))))return 0;
  if(!restricted){
   if((!strcmp(leaf,"python")||!strcmp(leaf,"python3")||!strcmp(leaf,"ruby"))&&
      (!strncmp(word,"-c",2)||!strncmp(word,"-e",2)||!strcmp(word,"pip")))return 0;
   if(!strcmp(leaf,"find")&&(!strncmp(word,"-exec",5)||!strncmp(word,"-ok",3)))return 0;
  }
  if(restricted){
   if(strpbrk(word,"*?[]{}~\n\r")||strstr(word,"/etc/")||strstr(word,"/proc/")||strstr(word,"/dev/"))return 0;
   if(*word=='/'&&!assisted_data_path(word))return 0;
  }else if(*word=='/'&&(!root||strncmp(word,root,strlen(root))||
            (word[strlen(root)]&&word[strlen(root)]!='/'))&&strcmp(word,"/dev/null"))return 0;
 }
 return 1;
}
static int snapshot_operand(const char *word,const char *root){
 size_t n=strlen(root);
 return !strncmp(word,root,n)&&(!word[n]||word[n]=='/');
}
/* Keep input producers visible together with an unverified consumer. Only
 * permit simple inspection filters to consume a pipeline automatically. */
static const char *assisted_reason(char *part,assisted_scope restricted,const char *root,int piped,int *creates){
 if(!restricted)for(char *p=part;*p;p++){
  if(*p=='*'&&p>part&&p[-1]=='/'&&(!p[1]||strchr(" \t",p[1]))) *p='@';
 }
 J *segments=dc_literal_shell_segments(part);
 J *item=segments&&json_object_array_length(segments)==1?json_object_array_get_idx(segments,0):NULL;
 J *words=item?get(item,"argv"):NULL;
 const char *reason="syntax";
 if(item&&!json_object_array_length(get(item,"statusVariables"))){
  int safe=assisted_words(words,restricted,root,piped,creates);
  reason=safe?NULL:restricted?"remote":"scope";
  if(!safe)for(size_t j=1;j<json_object_array_length(words);j++){
   const char *word=probe_arg(words,j);
   if(credential_path(word)){reason="credential";break;}
   if(git_control_path(word)){reason="git";break;}
   if(!restricted&&word[0]=='/'&&root&&!snapshot_operand(word,root))reason="outside";
  }
 }
 json_object_put(segments);
 return reason;
}
/* Only split shell lists at unquoted top-level boundaries. The offsets refer
 * to the original UTF-8 input, never the copy used for classification. A
 * compound shell grammar we cannot delimit must remain visible in full. */
static int assisted_list(const char *command,assisted_scope restricted,const char *root,J **review,int *creates){
 if(review)*review=NULL;
 if(!command||!*command||strlen(command)>16384)return 0;
 char *copy=strdup(command);
 J *items=json_object_new_array();
 if(!copy||!items)goto uncertain;
 size_t line=1,first=1,start=0,count=0;
 int conditional=0,piped=0;
 size_t group_start=0,group_line=0;
 const char *problem=NULL;
 char quote=0;
 for(size_t i=0;;i++){
  size_t comment=0;
  char c=command[i];
  if(c=='\r'||(c&&((unsigned char)c<32)&&c!='\t'&&c!='\n'))goto uncertain;
  if(c=='\\'&&quote!='\''){
   if(!command[i+1])goto uncertain;
   if(command[++i]=='\n'){
    /* A continuation between words keeps the original physical line count.
     * Never join two fragments of a program name for approval. */
    if(quote||i<2||!strchr(" \t",command[i-2]))goto uncertain;
    copy[i-1]=copy[i]=' ';line++;
   }
   continue;
  }
  if(c=='\''||c=='"'){
   if(!quote)quote=c;else if(quote==c)quote=0;
   continue;
  }
  if(quote!='\''&&(c=='`'||(c=='$'&&command[i+1]!='?')))goto uncertain;
  if(quote){
   if(!c)goto uncertain;
   if(c=='\n')line++;
   continue;
  }
  if(c=='#'&&(i==start||command[i-1]==' '||command[i-1]=='\t')){
   /* An escaped space is part of a word, not a comment boundary. */
   if(i!=start&&i>1&&command[i-2]=='\\')goto uncertain;
   if(i!=start)comment=i;
   while(command[i]&&command[i]!='\n')i++;
   c=command[i];if(!comment)start=i;
  }
  if(i==start&&(c==' '||c=='\t')){start++;continue;}
  if(c&&strchr("(){}<",c))goto uncertain;
  int pair=(c=='&'||c=='|')&&command[i+1]==c;
  if(c=='&'&&!pair){
   if(i>=2&&command[i-2]=='2'&&command[i-1]=='>'&&command[i+1]=='1')continue;
   goto uncertain;
  }
  int pipe=c=='|'&&!pair;
  if(c&&c!=';'&&c!='\n'&&!pair&&!pipe)continue;
  size_t end=comment?comment:i;
  while(end>start&&(command[end-1]==' '||command[end-1]=='\t'))end--;
  if(end>start){
   if(!piped){group_start=start;group_line=first;problem=NULL;if(++count>128)goto uncertain;}
   copy[end]=0;
   char *part=copy+start;
   size_t n=strcspn(part," \t");
   const char *syntax[]={"if","then","elif","else","fi","while","until","do","done","for","case","esac","function","select","alias","eval","source",".","exec","trap","set"};
   for(size_t j=0;j<sizeof syntax/sizeof *syntax;j++)
    if(strlen(syntax[j])==n&&!memcmp(part,syntax[j],n))goto uncertain;
   const char *reason=assisted_reason(part,restricted,root,piped,creates);
   if(!problem)problem=reason;
   if(!pipe&&problem){
    J *row=json_object_new_object();
    if(!row)goto uncertain;
    json_object_object_add(row,"line",json_object_new_int64(group_line));
    json_object_object_add(row,"start",json_object_new_int64(group_start));
    json_object_object_add(row,"end",json_object_new_int64(end));
    json_object_object_add(row,"reason",json_object_new_string(problem));
    if(json_object_array_add(items,row)){json_object_put(row);goto uncertain;}
   }
   conditional=pair||pipe;piped=pipe;
  }else if(pair||pipe||c==';'||(!c&&conditional))goto uncertain;
  if(!c)break;
  if(c=='\n')line++;
  if(pair)i++;
  first=line;start=i+1;
 }
 free(copy);
 int safe=count&&!json_object_array_length(items);
 if(review&&count>1&&!safe){
  J *summary=json_object_new_object();
  if(summary){
   json_object_object_add(summary,"total",json_object_new_int64(count));
   json_object_object_add(summary,"items",items);
   *review=summary;return 0;
  }
 }
 json_object_put(items);return safe;
uncertain:
 free(copy);json_object_put(items);return 0;
}
static int assisted_command(const char *name,J *args,assisted_scope restricted,const char *root,J **review,int *creates){
 const char *command=str(args,"command");
 if(command)return assisted_list(command,restricted,root,review,creates);
 J *words=dc_literal_command_argv("exec",args);
 int ok=!strcmp(name,"exec")&&literal_argv_valid(words)&&restricted==assisted_local&&!strcmp(probe_arg(words,0),"/usr/bin/base64")
  ?assisted_base64(words,root):assisted_words(words,restricted,root,0,creates);
 json_object_put(words);return ok;
}
/* 解析 shell 文本中的 heredoc 边界，供风险扫描与路径改写跳过字面正文。
 * 只接受能确定结束行的写法；遇到不支持的语法返回 0，调用方保留原文。 */
typedef struct { size_t body_start,body_end,header_start,header_end; int quoted; } mac_heredoc_span;
#define MAC_HEREDOC_MAX 8
static int mac_heredoc_spans(const char *source,mac_heredoc_span spans[],size_t max,size_t *count){
 *count=0;
 if(!source)return 0;
 size_t n=strlen(source);
 if(!n||n>65536)return 0;
 size_t pos=0;
 while(pos<n){
  size_t line_start=pos,header_end=pos;
  char quote=0;int comment=0;
  struct { char delimiter[129]; int quoted,strip_tabs; } pending[MAC_HEREDOC_MAX];
  size_t pending_count=0;
  while(pos<n){
   char c=source[pos];
   if(comment){if(c=='\n')break;pos++;continue;}
   if(quote=='\''){
    if(c=='\n')return 0;
    if(c=='\'')quote=0;
    pos++;continue;
   }
   if(quote=='"'){
    if(c=='\\'){if(pos+1>=n||source[pos+1]=='\n')return 0;pos+=2;continue;}
    if(c=='\n')return 0;
    if(c=='"')quote=0;
    pos++;continue;
   }
   if(c=='\n')break;
   if(c=='\\'){if(pos+1>=n||source[pos+1]=='\n')return 0;pos+=2;continue;}
   if(c=='\''||c=='"'){quote=c;pos++;continue;}
   if(c=='#'&&(pos==line_start||source[pos-1]==' '||source[pos-1]=='\t'||source[pos-1]==';'||source[pos-1]=='&'||source[pos-1]=='|')){comment=1;pos++;continue;}
   if(c=='<'&&pos+1<n&&source[pos+1]=='<'){
    if(pos+2<n&&source[pos+2]=='<')return 0;
    size_t q=pos+2;int strip=0;
    if(q<n&&source[q]=='-'){strip=1;q++;}
    while(q<n&&(source[q]==' '||source[q]=='\t'))q++;
    if(q>=n||source[q]=='\n')return 0;
    char delimiter[129];size_t length=0;int quoted=0;
    while(q<n){
     char d=source[q];
     if(d==' '||d=='\t'||d=='\n'||strchr(";|&<>()",d))break;
     if(d=='\''||d=='"'){
      char end=d;quoted=1;q++;
      while(q<n&&source[q]!=end){
       if(source[q]=='\n')return 0;
       if(end=='"'&&source[q]=='\\'){if(q+1>=n||source[q+1]=='\n')return 0;q++;}
       if(length>=128)return 0;
       delimiter[length++]=source[q++];
      }
      if(q>=n)return 0;
      q++;continue;
     }
     if(d=='\\'){
      quoted=1;if(q+1>=n||source[q+1]=='\n')return 0;
      if(length>=128)return 0;
      delimiter[length++]=source[q+1];q+=2;continue;
     }
     if((unsigned char)d<32||d==127)return 0;
     if(length>=128)return 0;
     delimiter[length++]=d;q++;
    }
    if(!length||pending_count>=MAC_HEREDOC_MAX)return 0;
    delimiter[length]=0;
    pending[pending_count].strip_tabs=strip;
    pending[pending_count].quoted=quoted;
    memcpy(pending[pending_count].delimiter,delimiter,length+1);
    pending_count++;pos=q;continue;
   }
   pos++;
  }
  header_end=pos;
  if(quote)return 0;
  if(!pending_count){if(pos<n)pos++;continue;}
  if(pos>=n)return 0;
  pos++;
  for(size_t k=0;k<pending_count;k++){
   size_t body_start=pos;int found=0;
   while(pos<=n){
    size_t line=pos,end=pos;
    while(end<n&&source[end]!='\n')end++;
    size_t compare=line;
    if(pending[k].strip_tabs)while(compare<end&&source[compare]=='\t')compare++;
    size_t length=strlen(pending[k].delimiter);
    if(end-compare==length&&!memcmp(source+compare,pending[k].delimiter,length)){
     size_t body_end=end<n?end+1:n;
     if(*count>=max)return 0;
     spans[(*count)++]=(mac_heredoc_span){body_start,body_end,line_start,header_end,pending[k].quoted};
     pos=body_end;found=1;break;
    }
    if(end>=n)break;
    pos=end+1;
   }
   if(!found)return 0;
  }
 }
 return 1;
}
/* 只有带引号分隔符、由数据写入/过滤程序消费的 heredoc 正文才是字面数据；
 * 解释器 stdin、管道、命令替换或未引号分隔符继续按原命令扫描。 */
static int mac_heredoc_data_header(const char *source,const mac_heredoc_span *span){
 const char *p=source+span->header_start,*end=source+span->header_end;
 char quote=0;int comment=0;
 for(const char *q=p;q<end;q++){
  char c=*q;
  if(comment)break;
  if(quote=='\''){if(c=='\'')quote=0;continue;}
  if(quote=='"'){
   if(c=='\\'){if(q+1>=end)return 0;q++;continue;}
   if(c=='"')quote=0;
   else if(c=='`'||(c=='$'&&q+1<end&&q[1]=='('))return 0;
   continue;
  }
  if(c=='\\'){if(q+1>=end)return 0;q++;continue;}
  if(c=='\''||c=='"'){quote=c;continue;}
  if(c=='#'&&(q==p||q[-1]==' '||q[-1]=='\t'||q[-1]==';'||q[-1]=='&'||q[-1]=='|')){comment=1;break;}
  if(c=='`'||(c=='$'&&q+1<end&&q[1]=='('))return 0;
  if(c==';'||c=='|'||c=='&'||c=='('||c==')'||c=='{'||c=='}')return 0;
 }
 if(quote)return 0;
 const char *q=p;
 while(q<end&&(*q==' '||*q=='\t'))q++;
 const char *start=q;
 while(q<end&&*q!=' '&&*q!='\t'&&!strchr("<>;|&()",*q))q++;
 size_t length=(size_t)(q-start);
 if(!length||length>128)return 0;
 char name[129];memcpy(name,start,length);name[length]=0;
 if(strchr(name,'\'')||strchr(name,'"')||strchr(name,'\\'))return 0;
 const char *base=strrchr(name,'/');base=base?base+1:name;
 static const char *const data[]={"cat","tee","head","tail","wc","grep","sort","uniq","tr","cut",
  "base64","shasum","sha256sum","md5sum","cksum","diff","jq","printf"};
 for(size_t i=0;i<sizeof data/sizeof *data;i++)if(!strcmp(base,data[i]))return 1;
 return 0;
}
/* 敏感扫描用：把已确认的数据 heredoc 正文替换为空白；无法确认返回 NULL，
 * 调用方按原文扫描，保持原有保守判定。 */
static char *mac_shell_without_data_heredocs(const char *source){
 mac_heredoc_span spans[MAC_HEREDOC_MAX];
 size_t count=0;
 if(!source||!mac_heredoc_spans(source,spans,MAC_HEREDOC_MAX,&count)||!count)return NULL;
 for(size_t i=0;i<count;i++)
  if(!spans[i].quoted||!mac_heredoc_data_header(source,&spans[i]))return NULL;
 char *copy=strdup(source);
 if(!copy)return NULL;
 for(size_t i=0;i<count;i++)
  for(size_t at=spans[i].body_start;at<spans[i].body_end;at++)
   if(copy[at]!='\n')copy[at]=' ';
 return copy;
}
/* 隔离执行器只看到私有工作树，命令中的工程绝对路径必须改写到快照内。
 * 仅改写命令行中的完整工程路径操作数；heredoc 正文、注释和 echo/printf/
 * cd 等可能影响输出或工作目录的命令保持原样，失败时返回 NULL 不做改写。 */
static char *mac_local_shell_map(const char *command,const char *root){
 if(!command||!root||root[0]!='/'||!root[1])return NULL;
 size_t n=strlen(command),r=strlen(root);
 if(!n||n>16384||!strstr(command,root))return NULL;
 mac_heredoc_span spans[MAC_HEREDOC_MAX];
 size_t span_count=0;
 if(!mac_heredoc_spans(command,spans,MAC_HEREDOC_MAX,&span_count))return NULL;
 char *out=malloc(n+1);
 if(!out)return NULL;
 size_t used=0,at=0,next_span=0;
 int first=1,changed=0;
 while(at<n){
  if(next_span<span_count&&at==spans[next_span].body_start){
   size_t end=spans[next_span].body_end;
   memcpy(out+used,command+at,end-at);used+=end-at;at=end;
   next_span++;first=1;continue;
  }
  char c=command[at];
  if(c=='\n'){out[used++]=c;at++;first=1;continue;}
  if(c==' '||c=='\t'){out[used++]=c;at++;continue;}
  if(c==';'||c=='&'||c=='|'){
   if((c=='&'||c=='|')&&at+1<n&&command[at+1]==c){out[used++]=c;out[used++]=c;at+=2;}
   else{out[used++]=c;at++;}
   first=1;continue;
  }
  if(c=='('||c==')'||c=='{'||c=='}'){free(out);return NULL;}
  if(c=='<'||c=='>'){out[used++]=c;at++;continue;}
  if(c=='#'&&(at==0||command[at-1]==' '||command[at-1]=='\t'||command[at-1]=='\n'||
     command[at-1]==';'||command[at-1]=='&'||command[at-1]=='|')){
   while(at<n&&command[at]!='\n'){
    if(next_span<span_count&&at==spans[next_span].body_start)break;
    out[used++]=command[at++];
   }
   continue;
  }
  size_t start=at;char quote=0;
  while(at<n){
   if(next_span<span_count&&at==spans[next_span].body_start)break;
   char d=command[at];
   if(quote=='\''){
    if(d=='\n'){free(out);return NULL;}
    if(d=='\'')quote=0;
    at++;continue;
   }
   if(quote=='"'){
    if(d=='\\'){if(at+1>=n||command[at+1]=='\n'){free(out);return NULL;}at+=2;continue;}
    if(d=='\n'){free(out);return NULL;}
    if(d=='`'||(d=='$'&&at+1<n&&command[at+1]=='(')){free(out);return NULL;}
    if(d=='"')quote=0;
    at++;continue;
   }
   if(d=='\\'){if(at+1>=n||command[at+1]=='\n'){free(out);return NULL;}at+=2;continue;}
   if(d=='\''||d=='"'){quote=d;at++;continue;}
   if(d=='`'||(d=='$'&&at+1<n&&command[at+1]=='(')){free(out);return NULL;}
   if(d==' '||d=='\t'||d=='\n'||d==';'||d=='&'||d=='|'||d=='<'||d=='>'||
      d=='('||d==')'||d=='{'||d=='}')break;
   at++;
  }
  if(quote||at==start){free(out);return NULL;}
  size_t end=at;
  if(first){
   if(memchr(command+start,'\'',end-start)||memchr(command+start,'"',end-start)||
      memchr(command+start,'\\',end-start)){free(out);return NULL;}
   size_t length=end-start;
   if(length>128){free(out);return NULL;}
   char name[129];memcpy(name,command+start,length);name[length]=0;
   const char *base=strrchr(name,'/');base=base?base+1:name;
   if(!strcmp(base,"echo")||!strcmp(base,"printf")||!strcmp(base,"cd")||
      !strcmp(base,"eval")||!strcmp(base,"exec")||!strcmp(base,"source")||
      !strcmp(base,".")||!strcmp(base,"trap")||!strcmp(base,"set")){free(out);return NULL;}
   first=0;
   memcpy(out+used,command+start,length);used+=length;continue;
  }
  size_t content=start;char lead=0;
  if(content<end&&(command[content]=='\''||command[content]=='"')){lead=command[content];content++;}
  size_t content_length=end-content;
  int map=content_length>=r&&!memcmp(command+content,root,r);
  size_t after=content+r;
  if(map&&after<end){
   char next=command[after];
   if(next!='/'&&!(lead&&next==lead&&after+1==end))map=0;
  }
  if(map){
   size_t content_end=end;
   if(lead&&content_end>content&&command[content_end-1]==lead)content_end--;
   for(size_t k=after;k+2<content_end;k++){
    if(command[k]!='/'||command[k+1]!='.'||command[k+2]!='.')continue;
    if(k+3==content_end||command[k+3]=='/'){free(out);return NULL;}
   }
   if(lead)out[used++]=lead;
   out[used++]='.';
   memcpy(out+used,command+after,end-after);used+=end-after;
   changed=1;
  }else{
   memcpy(out+used,command+start,end-start);used+=end-start;
  }
 }
 out[used]=0;
 if(!changed){free(out);return NULL;}
 return out;
}
/* 换行只允许出现在单引号脚本内部。只在校验副本上换成空格，复用严格取词；
 * 派发时只缩短已声明版本的末尾文件操作数。脚本、审批原文和风险扫描不变。 */
static char *mac_multiline_edit_map(const char *command,const char *root,J *versions){
 if(!command||!versions||!strchr(command,'\n')||strlen(command)>16384||!root[1])return NULL;
 char *copy=strdup(command);
 if(!copy)return NULL;
 char *start=copy;
 int quoted=0;
 for(char *p=copy;*p;p++){
  if(*p=='\''){quoted=!quoted;continue;}
  if(quoted){if(*p=='\n')*p=' ';continue;}
  if(*p=='\n'||*p=='\\'||*p=='"'){free(copy);return NULL;}
  if(*p==' '||*p=='\t')start=p+1;
 }
 J *words=quoted?NULL:dc_literal_broker_words(copy);
 size_t n=words?json_object_array_length(words):0;
 int edit=0;
 if(n>=5){
  const char *tool=probe_arg(words,0);
  if(!strcmp(tool,"sed")||!strcmp(tool,"/usr/bin/sed")){
   edit=!strcmp(probe_arg(words,1),"-i")&&!*probe_arg(words,2);
   if(n!=5){
    edit=edit&&!(n%2);
    for(size_t i=3;edit&&i+1<n;i+=2)edit=!strcmp(probe_arg(words,i),"-e");
   }
  }else if(!strcmp(tool,"perl")||!strcmp(tool,"/usr/bin/perl")){
   size_t i=!strcmp(probe_arg(words,1),"-0777")?2:1;
   edit=n==i+4&&!strcmp(probe_arg(words,i),"-i")&&!strcmp(probe_arg(words,i+1),"-pe");
  }
 }
 const char *path=edit?probe_arg(words,n-1):NULL;
 size_t r=strlen(root);
 char *target=start+(*start=='\'');
 int valid=path&&snapshot_operand(path,root)&&path[r]=='/'&&get(versions,path+r+1)&&
  !strncmp(target,root,r)&&target[r]=='/'&&!strchr(command+(start-copy),'\n');
 json_object_put(words);
 if(!valid){free(copy);return NULL;}
 memcpy(copy,command,strlen(command)+1);
 *target='.';
 memmove(target+1,target+r,strlen(target+r)+1);
 return copy;
}
/* The signed helper starts at the root of its private copy. Translate only
 * complete path operands of a literal command. Never substitute inside code,
 * assignments, regexes, or URLs. No replacement contains shell syntax. */
static J *snapshot_arguments(const files *s,const char *name,J *args){
 const char *root=s->bound_read_path;
 if(!root||s->isolated_commands!=2)return NULL;
 int assisted=assisted_command(name,args,assisted_local,root,NULL,NULL);
 if(!assisted&&strcmp(name,"shell"))return NULL;
 const char *command=str(args,"command");
 J *copy=NULL;
 if(json_object_deep_copy(args,&copy,NULL))return NULL;
 size_t n=strlen(root);
 if(!strcmp(name,"exec")){
  J *words=get(copy,"argv");
  for(size_t i=0;i<json_object_array_length(words);i++){
   const char *word=probe_arg(words,i);
   if(snapshot_operand(word,root)){
    char relative[PATH_MAX];
    int len=snprintf(relative,sizeof relative,".%s",word+n);
    if(len<0||len>=(int)sizeof relative)goto unchanged;
    json_object_array_put_idx(words,i,json_object_new_string(relative));
   }
  }
  return copy;
 }
 if(!assisted){
  char *mapped_shell=mac_local_shell_map(command,root);
  if(!mapped_shell)mapped_shell=mac_multiline_edit_map(command,root,get(args,"expected_sha256"));
  if(!mapped_shell){json_object_put(copy);return NULL;}
  json_object_object_add(copy,"command",json_object_new_string(mapped_shell));
  free(mapped_shell);return copy;
 }
 if(!command||!strstr(command,root))goto unchanged;
 char *mapped=strdup(command);
 if(!mapped)goto unchanged;
 char quote=0;int first=1;
 for(char *p=mapped;*p;){
  if(!quote&&strchr(" \t;&|\n",*p)){if(*p==';'||*p=='&'||*p=='|'||*p=='\n')first=1;p++;continue;}
  char *word=p;
  while(*p&&(quote||!strchr(" \t;&|\n",*p))){
   if(*p=='\\'&&quote!='\''&&p[1]){p+=2;continue;}
   if(*p=='\''||*p=='"'){if(!quote)quote=*p;else if(*p==quote)quote=0;}
   p++;
  }
  if(first){
   /* A changed cwd would invalidate all remaining root-relative operands. */
   if((p-word==4&&!memcmp(word,"echo",4))||(p-word==6&&!memcmp(word,"printf",6))||
      memchr(word,'\'',p-word)||memchr(word,'"',p-word)||memchr(word,'\\',p-word)||
      (p-word==2&&!memcmp(word,"cd",2))){free(mapped);goto unchanged;}
   first=0;continue;
  }
  char q=*word=='\''||*word=='"'?*word++:0;
  if((size_t)(p-word)<n||strncmp(word,root,n))continue;
  char *after=word+n;
  if(after<p&&*after!='/'&&(!q||*after!=q||(after+1<p&&after[1]!='/')))continue;
  *word='.';memmove(word+1,after,strlen(after)+1);p-=n-1;
 }
 json_object_object_add(copy,"command",json_object_new_string(mapped));free(mapped);
 return copy;
unchanged:
 json_object_put(copy);return NULL;
}
