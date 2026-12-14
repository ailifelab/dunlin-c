/* Approval only. Never execute the parser's copy or downgrade an effect to a
 * read. Remote shells and persistent sessions have no fresh local sandbox. */
static int assisted_words(J *words,int restricted,const char *root){
 if(!json_object_is_type(words,json_type_array)||!json_object_array_length(words))return 0;
 const char *program=probe_arg(words,0);
 if(!program||!*program)return 0;
 const char *leaf=strrchr(program,'/');
 if(leaf&&strncmp(program,"/bin/",5)&&strncmp(program,"/usr/bin/",9))return 0;
 if(leaf&&strchr(program+(program[1]=='b'?5:9),'/'))return 0;
 leaf=leaf?leaf+1:program;
 static const char *const inspect[]={"ls","du","pwd","uname","whoami","id","df","uptime","date","wc","head","tail","stat","echo","true","false"};
 static const char *const local[]={"cat","git","rg","grep","sed","awk","sort","uniq","cut","diff","cmp","file","find","mkdir","touch","cp","mv","rm","rmdir","make","cmake","ninja","swift","swiftc","clang","cc","gcc","xcodebuild","go","cargo","npm","npx","pnpm","yarn","python","python3","pytest","ruby","java","javac","curl","tar","zip","unzip","shasum","printf","cd","test","which","realpath","dirname","basename","tr","tee","jq"};
 int known=0;
 for(size_t i=0;i<sizeof inspect/sizeof *inspect;i++)if(!strcmp(leaf,inspect[i]))known=1;
 if(!restricted)for(size_t i=0;i<sizeof local/sizeof *local;i++)if(!strcmp(leaf,local[i]))known=1;
 if(!known)return 0;
 if(restricted&&(!strcmp(leaf,"date")||!strcmp(leaf,"stat")||!strcmp(leaf,"id"))&&json_object_array_length(words)>1)return 0;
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
   if(*word=='-'&&strspn(word,"-lahsdFirtun0123456789")!=strlen(word))return 0;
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
static const char *assisted_reason(char *part,int restricted,const char *root,int piped){
 if(!restricted)for(char *p=part;*p;p++){
  if(*p=='*'&&p>part&&p[-1]=='/'&&(!p[1]||strchr(" \t",p[1]))) *p='@';
 }
 J *segments=dc_literal_shell_segments(part);
 J *item=segments&&json_object_array_length(segments)==1?json_object_array_get_idx(segments,0):NULL;
 J *words=item?get(item,"argv"):NULL;
 const char *reason="syntax";
 if(item&&!json_object_array_length(get(item,"statusVariables"))){
  int safe=assisted_words(words,restricted,root);
  reason=safe?NULL:restricted?"remote":"scope";
  if(safe&&piped){
   const char *program=probe_arg(words,0),*leaf=strrchr(program,'/');
   leaf=leaf?leaf+1:program;
   const char *filters[]={"grep","wc","head","tail","cut","tr","cat","uniq"};
   reason="pipeline";
   for(size_t j=0;j<sizeof filters/sizeof *filters;j++)if(!strcmp(leaf,filters[j]))reason=NULL;
  }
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
static int assisted_list(const char *command,int restricted,const char *root,J **review){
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
   const char *reason=assisted_reason(part,restricted,root,piped);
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
static int assisted_command(J *args,int restricted,const char *root,J **review){
 const char *command=str(args,"command");
 if(command)return assisted_list(command,restricted,root,review);
 J *words=dc_literal_command_argv("exec",args);
 int ok=assisted_words(words,restricted,root);json_object_put(words);return ok;
}
/* The signed helper starts at the root of its private copy. Translate only
 * complete path operands of a literal command. Never substitute inside code,
 * assignments, regexes, or URLs. No replacement contains shell syntax. */
static J *snapshot_arguments(const files *s,const char *name,J *args){
 const char *root=s->bound_read_path;
 if(!root||s->isolated_commands!=2||!assisted_command(args,0,root,NULL))return NULL;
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
