/* macOS-only host extension. Keep the portable parser/contract unchanged. */
#include <limits.h>
#include <strings.h>

static int mac_sensitive_path(const char *path){
    const char *names[]={".env",".ssh",".gnupg",".aws",".kube",".azure",".docker",
        ".netrc",".npmrc",".pypirc","credentials.json","secrets.json","id_rsa","id_dsa","id_ecdsa","id_ed25519"};
    for(const char *part=path;part&&*part;){
        const char *slash=strchr(part,'/');size_t n=slash?(size_t)(slash-part):strlen(part);
        for(size_t i=0;i<sizeof names/sizeof *names;i++)if(n==strlen(names[i])&&!strncasecmp(part,names[i],n))return 1;
        if((n>5&&!strncasecmp(part,".env.",5))||(n>=4&&(!strncasecmp(part+n-4,".pem",4)||!strncasecmp(part+n-4,".key",4)||!strncasecmp(part+n-4,".p12",4)||!strncasecmp(part+n-4,".pfx",4))))return 1;
        part=slash?slash+1:NULL;
    }
    return 0;
}

static int mac_inside(const char *path,const char *root){
    size_t n=root?strlen(root):0;
    return n&&(!strcmp(path,root)||(!strncmp(path,root,n)&&path[n]=='/'));
}
static int mac_path(const char *path,const char *workspace,const char *home,int file){
    char resolved[PATH_MAX];struct stat st;
    if(!path||path[0]!='/'||mac_sensitive_path(path)||!realpath(path,resolved)||strcmp(path,resolved)||
       stat(path,&st)||(file&&!S_ISREG(st.st_mode)))return 0;
    /* realpath equality excludes dot components and symlink escapes. */
    return mac_inside(path,workspace)||(file&&mac_inside(path,home));
}
/* Only the two stderr forms may occur between words. They are observations,
 * not executable text. The original literal parser still rejects everything
 * else, including expansion and arbitrary output/input redirection. */
static J *mac_literal(const char *source){
    size_t n=source?strlen(source):0;
    if(!n||n>16384)return NULL;
    char *copy=strdup(source),quote=0;
    if(!copy)return NULL;
    for(size_t i=0;i<n;i++){
        char c=copy[i];
        if(c=='\\'&&quote!='\''){if(!copy[++i]){free(copy);return NULL;}continue;}
        if(c=='\''||c=='"'){if(c==quote)quote=0;else if(!quote)quote=c;continue;}
        if(quote||c!='2'||(i&&copy[i-1]!=' '&&copy[i-1]!='\t'))continue;
        const char *forms[]={"2>&1","2>/dev/null"};
        for(size_t j=0;j<2;j++){
            size_t length=strlen(forms[j]);
            if(!strncmp(copy+i,forms[j],length)&&
               (!copy[i+length]||copy[i+length]==' '||copy[i+length]=='\t')){
                memset(copy+i,' ',length);i+=length-1;break;
            }
        }
    }
    J *variables=NULL,*a=literal(copy,&variables);
    free(copy);
    if(variables&&json_object_array_length(variables)){json_object_put(a);a=NULL;}
    json_object_put(variables);return a;
}
static J *mac_pipeline(const char *tool,J *args){
    if(!tool||!json_object_is_type(args,json_type_object))return NULL;
    if(!strcmp(tool,"exec")){
        J *argv=dc_literal_command_argv(tool,args),*plan=json_object_new_array();
        if(!argv||!plan){json_object_put(argv);json_object_put(plan);return NULL;}
        if(json_object_array_add(plan,argv)){json_object_put(argv);json_object_put(plan);return NULL;}
        return plan;
    }
    const char *source=!strcmp(tool,"shell")?text(args,"command"):NULL;
    if(!source||!*source||strlen(source)>16384)return NULL;
    char *copy=strdup(source),*start=copy,quote=0;
    J *plan=json_object_new_array();
    if(!copy||!plan)goto invalid;
    for(char *p=copy;;p++){
        char c=*p;
        if(!c||(!quote&&c=='|')){
            if(c&&p[1]=='|')goto invalid;
            *p=0;J *a=mac_literal(start);
            if(!a)goto invalid;
            if(json_object_array_length(plan)==8||json_object_array_add(plan,a)){json_object_put(a);goto invalid;}
            if(!c)break;
            start=p+1;
        }else if(c=='\\'&&quote!='\''){if(!p[1])goto invalid;p++;}
        else if(c=='\''||c=='"'){if(c==quote)quote=0;else if(!quote)quote=c;}
    }
    free(copy);return plan;
invalid:free(copy);json_object_put(plan);return NULL;
}
static int mac_decimal(const char *s){
    if(!s||!*s)return 0;
    unsigned value=0;
    for(;*s;s++){if(*s<'0'||*s>'9'||value>100000)return 0;value=value*10+(unsigned)(*s-'0');}
    return value>0&&value<=100000;
}
/* 仅项目内的独立单区间可读到文件末尾。命令解析器先排除变量替换，
 * 因此这里的 $ 只能是字面量，且后面必须立即以 p 结束整个参数。 */
static int mac_print_to_end(J *a){
    const char *p=arg(a,2);
    size_t n=strspn(p,"0123456789");
    return !strcmp(arg(a,1),"-n")&&n&&n<=6&&*p!='0'&&!strcmp(p+n,",$p");
}
/* 多段必须逐项完全匹配，不能退化为接受任意 sed 脚本。 */
static int mac_print_lines(J *a,unsigned limit){
    if(strcmp(arg(a,1),"-n"))return 0;
    const char *p=arg(a,2);
    for(unsigned i=0;i<limit;i++){
        size_t length=strspn(p,"0123456789");
        if(!length||length>6||*p=='0')return 0;
        p+=length;
        if(*p==','){
            length=strspn(++p,"0123456789");
            if(!length||length>6||*p=='0')return 0;
            p+=length;
        }
        if(*p++!='p')return 0;
        if(!*p)return 1;
        if(*p++!=';')return 0;
    }
    return 0;
}
static int mac_filter(J *a,const char *base){
    size_t n=json_object_array_length(a);
    if(!strcmp(base,"sed"))return n==3&&mac_print_lines(a,1);
    if(!strcmp(base,"head")||!strcmp(base,"tail"))
        return n==1||(n==3&&!strcmp(arg(a,1),"-n")&&mac_decimal(arg(a,2)));
    if(!strcmp(base,"wc"))return n==1||(n==2&&(!strcmp(arg(a,1),"-l")||!strcmp(arg(a,1),"-c")||!strcmp(arg(a,1),"-w")));
    if(!strcmp(base,"sort"))return n==1||(n==2&&(!strcmp(arg(a,1),"-r")||!strcmp(arg(a,1),"-u")||!strcmp(arg(a,1),"-n")));
    /* grep takes one literal pattern, never a path, recursive mode or a
     * pattern-file. -F is intentionally the bounded filter grammar. */
    return !strcmp(base,"grep")&&((n==2&&arg(a,1)[0]!='-')||
        (n==3&&(!strcmp(arg(a,1),"-F")||!strcmp(arg(a,1),"-v"))&&arg(a,2)[0]!='-'));
}
/* Canonical paths are metadata only. Existing components must exist without
 * symlinks; execution reopens with the host no-follow walker. */
static int mac_operand(J *a,size_t i,const char *workspace,const char *home,int file,int workspace_only){
    const char *v=arg(a,i);char path[PATH_MAX];
    if(!strncmp(v,"./",2)&&v[2]&&v[2]!='/')v+=2;
    if(v[0]=='/'){if(strlen(v)>=sizeof path)return 0;snprintf(path,sizeof path,"%s",v);}
    else if(!strcmp(v,"."))snprintf(path,sizeof path,"%s",workspace?workspace:"");
    else if(snprintf(path,sizeof path,"%s/%s",workspace?workspace:"",v)>=(int)sizeof path)return 0;
    if(!mac_path(path,workspace,workspace_only?NULL:home,file)||
       (workspace_only&&!mac_inside(path,workspace)))return 0;
    J *value=json_object_new_string(path);
    if(!value)return 0;
    if(json_object_array_put_idx(a,i,value)){json_object_put(value);return 0;}return 1;
}
static int mac_name(const char *v){return v&&*v&&strlen(v)<=128&&strspn(v,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+.-")==strlen(v)&&v[0]!='-';}
static int mac_git(J *a,const char *workspace,const char *home){
    size_t n=json_object_array_length(a);if(n<2)return 0;
    const char *sub=arg(a,1);
    if(!strcmp(sub,"remote"))return n==3&&!strcmp(arg(a,2),"-v");
    if(!strcmp(sub,"stash"))return n==3&&!strcmp(arg(a,2),"list");
    if(!strcmp(sub,"branch")){
        for(size_t i=2;i<n;i++)if(strcmp(arg(a,i),"-a")&&strcmp(arg(a,i),"-r")&&strcmp(arg(a,i),"-v")&&strcmp(arg(a,i),"--list")&&strcmp(arg(a,i),"--show-current"))return 0;
        return 1;
    }
    if(strcmp(sub,"status")&&strcmp(sub,"log")&&strcmp(sub,"diff")&&strcmp(sub,"show")&&strcmp(sub,"rev-parse"))return 0;
    int paths=0;
    for(size_t i=2;i<n;i++){
        const char *v=arg(a,i);
        if(paths){if(!mac_operand(a,i,workspace,home,0,1))return 0;continue;}
        if(!strcmp(v,"--")){paths=1;continue;}
        if(!strcmp(sub,"status")){
            if(strcmp(v,"--short")&&strcmp(v,"-s")&&strcmp(v,"--branch")&&strcmp(v,"-b")&&strcmp(v,"-sb")&&strcmp(v,"-bs")&&strcmp(v,"--porcelain")&&strcmp(v,"--porcelain=v1")&&strcmp(v,"--porcelain=v2")&&strcmp(v,"-uno"))return 0;
        }else if(!strcmp(sub,"rev-parse")){
            if(strcmp(v,"--show-toplevel")&&strcmp(v,"--git-dir")&&strcmp(v,"--is-inside-work-tree")&&strcmp(v,"--short")&&strcmp(v,"--verify")&&(!mac_name(v)||strchr(v,'/')))return 0;
        }else if(v[0]=='-'){
            if(v[1]&&strcmp(sub,"diff")&&mac_decimal(v+1))continue;
            if(!strcmp(v,"-n")&&strcmp(sub,"diff")&&i+1<n&&mac_decimal(arg(a,i+1))){i++;continue;}
            const char *safe[]={"--oneline","--stat","--name-only","--name-status","--numstat","--shortstat","--no-patch","-p","--patch","--cached","--staged","--no-ext-diff","--no-textconv","--no-color","--check","--summary","--compact-summary"};int ok=0;
            for(size_t j=0;j<sizeof safe/sizeof *safe;j++)if(!strcmp(v,safe[j]))ok=1;
            if(!ok)return 0;
        }else if(!mac_name(v))return 0;
    }
    return 1;
}
static int mac_grep(J *a,const char *workspace,const char *home,int filter,J *standalone){
    size_t n=json_object_array_length(a),i=1;int recursive=0,extended=0,fixed=0;
    for(;i<n&&arg(a,i)[0]=='-';i++){
        const char *v=arg(a,i);if(!v[1]||strspn(v+1,filter?"FEincv":"FEinvr")!=strlen(v+1))return 0;
        recursive|=strchr(v,'r')!=NULL;
        extended|=strchr(v,'E')!=NULL;
        fixed|=strchr(v,'F')!=NULL;
    }
    if(i>=n||!arg(a,i)[0])return 0;i++;
    if(filter)return i==n;
    /* 扩展表达式只交给固定的系统 grep 读取一个项目文件。过滤器沿用原规则，
     * 不能把含重定向、回退、递归或多文件的整条命令降为单文件观察。 */
    if(extended){
        if(!standalone||fixed||recursive||n-i!=1||arg(a,i-1)[0]=='/')return 0;
        J *words=dc_literal_broker_words(text(standalone,"command"));
        int exact=words&&json_object_equal(words,a);
        json_object_put(words);
        return exact&&mac_operand(a,i,workspace,NULL,1,1);
    }
    if(i==n||(recursive&&n-i!=1))return 0;
    for(;i<n;i++)if(!mac_operand(a,i,workspace,home,!recursive,recursive))return 0;
    return 1;
}
static int mac_first(J *a,const char *workspace,const char *home,char selected[256],J *standalone){
    const char *name=arg(a,0),*base=strrchr(name,'/');base=base?base+1:name;
    size_t n=json_object_array_length(a);
    if(!strcmp(base,"command")){
        size_t at=n==3&&!strcmp(arg(a,1),"-v")?2:n==4&&!strcmp(arg(a,1),"-p")&&!strcmp(arg(a,2),"-v")?3:0;
        if(!at||!mac_name(arg(a,at))||!system_program("which","which",selected))return 0;
        J *v=json_object_new_string(arg(a,at));if(!v)return 0;
        if(json_object_array_put_idx(a,1,v)){json_object_put(v);return 0;}
        return json_object_array_del_idx(a,2,n-2)==0;
    }
    if(!system_program(name,base,selected))return 0;
    if(!strcmp(base,"sleep")){
        const char *seconds=n==2?arg(a,1):"";
        return !strcmp(seconds,"0")||(mac_decimal(seconds)&&atoi(seconds)<=120);
    }
    if(!strcmp(base,"lsof")){
        if(n!=4||strcmp(arg(a,1),"-nP")||strncmp(arg(a,2),"-iTCP:",6)||
           strcmp(arg(a,3),"-sTCP:LISTEN"))return 0;
        const char *port=arg(a,2)+6;
        return mac_decimal(port)&&atoi(port)<=65535;
    }
    /* One pinned file only. No follow mode, stdin or extra operands. */
    if(!strcmp(base,"tail")||!strcmp(base,"wc")){
        if(n<2||arg(a,n-1)[0]=='-')return 0;
        if(n!=2){
            if(!strcmp(base,"tail")){
                if(n!=4||strcmp(arg(a,1),"-n")||!mac_decimal(arg(a,2)))return 0;
            }else if(n!=3||(strcmp(arg(a,1),"-l")&&strcmp(arg(a,1),"-c")&&strcmp(arg(a,1),"-w")))return 0;
        }
        return mac_operand(a,n-1,workspace,home,1,0);
    }
    if(!strcmp(base,"sed")){
        if(n!=4||arg(a,3)[0]=='-')return 0;
        if(mac_print_lines(a,1))return mac_operand(a,3,workspace,home,1,0);
        // 只处理项目内单个普通文件。严格取词，连 2>/dev/null 也不能在校验前被消去。
        if(!standalone||(!mac_print_lines(a,8)&&!mac_print_to_end(a)))return 0;
        J *original=dc_literal_broker_words(text(standalone,"command"));
        int exact=original&&json_object_equal(original,a);
        json_object_put(original);
        struct stat st;
        return exact&&mac_operand(a,3,workspace,home,1,1)&&!lstat(arg(a,3),&st)&&
               S_ISREG(st.st_mode)&&st.st_nlink==1;
    }
    if(!strcmp(base,"cat")){
        size_t i=n>1&&!strcmp(arg(a,1),"--")?2:1;if(i==n)return 0;
        for(;i<n;i++)if(!mac_operand(a,i,workspace,home,1,0))return 0;return 1;
    }
    if(!strcmp(base,"ls")){
        unsigned paths=0;
        for(size_t i=1;i<n;i++){
            const char *v=arg(a,i);
            if(v[0]=='-'&&v[1]&&strspn(v+1,"alh1dtSGF@")==strlen(v+1))continue;
            if(!mac_operand(a,i,workspace,home,0,1)||++paths>1)return 0;
        }
        return 1;
    }
    if(!strcmp(base,"git"))return workspace&&mac_git(a,workspace,home);
    if(!strcmp(base,"grep"))return mac_grep(a,workspace,home,0,standalone);
    if(!strcmp(base,"find")){
        if(n<2||!mac_operand(a,1,workspace,home,0,1))return 0;
        for(size_t i=2;i<n;i++){
            const char *v=arg(a,i);
            if(!strcmp(v,"-print")||!strcmp(v,"-print0")||!strcmp(v,"-empty"))continue;
            if(i+1>=n)return 0;const char *value=arg(a,++i);
            if(!strcmp(v,"-name")||!strcmp(v,"-iname")){if(strchr(value,'/')||strlen(value)>256)return 0;}
            else if(!strcmp(v,"-type")){if(strcmp(value,"f")&&strcmp(value,"d")&&strcmp(value,"l"))return 0;}
            else if(!strcmp(v,"-maxdepth")||!strcmp(v,"-mindepth")){if(strcmp(value,"0")&&!mac_decimal(value))return 0;}
            else return 0;
        }return 1;
    }
    if(!strcmp(base,"ps"))return n==1||(n==2&&(!strcmp(arg(a,1),"-ax")||!strcmp(arg(a,1),"aux")||!strcmp(arg(a,1),"-ef")));
    if(!strcmp(base,"df")||!strcmp(base,"du")){
        unsigned paths=0;
        for(size_t i=1;i<n;i++){
            const char *v=arg(a,i);if(v[0]=='-'&&v[1]&&strspn(v+1,!strcmp(base,"df")?"hki":"shk") == strlen(v+1))continue;
            if(++paths>1||!mac_operand(a,i,workspace,home,0,1))return 0;
        }return 1;
    }
    if(!strcmp(base,"which"))return n==2&&mac_name(arg(a,1));
    if(!strcmp(base,"whoami"))return n==1;
    if(!strcmp(base,"id"))return n==1||(n==2&&(!strcmp(arg(a,1),"-u")||!strcmp(arg(a,1),"-g")||!strcmp(arg(a,1),"-un")||!strcmp(arg(a,1),"-gn")));
    if(!strcmp(base,"uname")){
        for(size_t i=1;i<n;i++){const char *v=arg(a,i);if(v[0]!='-'||!v[1]||strspn(v+1,"amnprsv")!=strlen(v+1))return 0;}return 1;
    }
    const char *safe[]={"pwd","date","sw_vers","echo","printf"};
    for(size_t i=0;i<sizeof safe/sizeof *safe;i++)if(!strcmp(base,safe[i]))return options(a,base);
    return 0;
}
J *dc_macos_readonly_plan(const char *tool,J *args,const char *workspace,const char *home){
    J *plan=mac_pipeline(tool,args);
    if(!plan)return NULL;
    J *standalone=!strcmp(tool,"shell")&&json_object_object_length(args)==1&&json_object_array_length(plan)==1?args:NULL;
    for(size_t i=0;i<json_object_array_length(plan);i++){
        J *a=json_object_array_get_idx(plan,i);char selected[256];
        const char *name=arg(a,0),*base=strrchr(name,'/');base=base?base+1:name;
        if(!i&&json_object_array_length(plan)>1&&(!strcmp(base,"sleep")||!strcmp(base,"lsof"))){
            json_object_put(plan);return NULL;
        }
        if(!(i?system_program(name,base,selected)&&(!strcmp(base,"grep")?mac_grep(a,workspace,home,1,NULL):mac_filter(a,base)):mac_first(a,workspace,home,selected,standalone))){json_object_put(plan);return NULL;}
        J *v=json_object_new_string(selected);
        if(!v||json_object_array_put_idx(a,0,v)){json_object_put(v);json_object_put(plan);return NULL;}
    }
    return plan;
}
/* Key construction must fail closed: omitting a target or the complete argv
 * on allocation failure would silently broaden a remembered authorization. */
static int mac_class_item(J *array,J *value){
    if(!value)return 0;
    if(!json_object_array_add(array,value))return 1;
    json_object_put(value);return 0;
}
static int mac_class_member(J *object,const char *name,J *value){
    if(!value)return 0;
    if(!json_object_object_add(object,name,value))return 1;
    json_object_put(value);return 0;
}
J *dc_macos_command_class(const char *tool,J *args,const char *workspace,const char *home){
    if(!tool||!args||!workspace||workspace[0]!='/')return NULL;
    J *literal_plan=mac_pipeline(tool,args);
    if(!literal_plan||json_object_array_length(literal_plan)!=1){json_object_put(literal_plan);return NULL;}
    J *a=json_object_array_get_idx(literal_plan,0);
    const char *exe=arg(a,0),*base=strrchr(exe,'/');base=base?base+1:exe;
    if(!*exe){json_object_put(literal_plan);return NULL;}
    /* These require individual consent even after a turn-class decision.
     * SSH stays exclusively under its existing host/identity class parser. */
    const char *individual[]={"docker","ssh","rm","pip","pip3","brew","export","env","sudo","sh","bash","zsh","command","exec"};
    for(size_t i=0;i<sizeof individual/sizeof *individual;i++)if(!strcasecmp(base,individual[i])){json_object_put(literal_plan);return NULL;}
    int per_call=strchr(exe,'=')!=NULL;
    if(!strcasecmp(base,"docker"))for(size_t i=1;i<json_object_array_length(a);i++)if(!strcasecmp(arg(a,i),"run"))per_call=1;
    if(per_call){json_object_put(literal_plan);return NULL;}
    J *plan=dc_macos_readonly_plan(tool,args,workspace,home),*out=json_object_new_object();
    /* Keep existing trusted version/GET probes in the read-only class too.
     * ls/cat must use the stricter host-path policy above, not this fallback.
     * This canonical argv is a key only; it grants no execution route. */
    J *legacy=!plan&&strcmp(base,"ls")&&strcmp(base,"cat")&&strcmp(base,"uname")?dc_readonly_command(tool,args):NULL;
    if(legacy){
        J *canonical=dc_literal_command_argv("shell",legacy);
        if(canonical){plan=json_object_new_array();if(!plan||json_object_array_add(plan,canonical)){json_object_put(canonical);json_object_put(plan);plan=NULL;}}
        json_object_put(legacy);
    }
    if(!out){json_object_put(plan);json_object_put(literal_plan);return NULL;}
    J *target=json_object_new_array();
    if(!target){json_object_put(out);json_object_put(plan);json_object_put(literal_plan);return NULL;}
    int complete=mac_class_item(target,json_object_new_string(workspace));
    if(plan){
        a=json_object_array_get_idx(plan,0);exe=arg(a,0);
        for(size_t i=1;complete&&i<json_object_array_length(a);i++)if(arg(a,i)[0]=='/')complete=mac_class_item(target,json_object_get(json_object_array_get_idx(a,i)));
    }else{
        /* Full source equality for shell also retains quoting and redirection
         * bytes that argv alone discards. Exec retains the complete JSON. */
        if(complete)complete=mac_class_item(target,json_object_get(args));
    }
    const char *encoded=complete?json_object_to_json_string_ext(target,JSON_C_TO_STRING_PLAIN):NULL;
    complete=encoded&&mac_class_member(out,"executable",json_object_new_string(exe))&&
        mac_class_member(out,"target",json_object_new_string(encoded))&&
        mac_class_member(out,"readonly",json_object_new_boolean(plan!=NULL));
    if(!complete){json_object_put(out);out=NULL;}
    json_object_put(target);json_object_put(plan);json_object_put(literal_plan);return out;
}
