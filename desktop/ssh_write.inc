/* 远端写入按文件效果判定。旧命令仅用于提取字面数据，自动批准后绝不执行原文。 */
enum { ssh_part_limit=12000, ssh_file_limit=64*1024*1024 };

static int ssh_write_path(const char *path){
    if(!path)return 0;
    const char *name=NULL;
    if(!strncmp(path,"/tmp/",5))name=path+5;
    else if(!strncmp(path,"/var/tmp/",9))name=path+9;
    if(!name||strlen(name)>255||!dc_project_script_input_allowed(name))return 0;
    for(;;){
        if(!*name||*name=='.'||*name=='-')return 0;
        name+=strspn(name,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-");
        if(!*name)return 1;
        if(*name!='/')return 0;
        name++;
    }
}

static int ssh_write_valid(J *write){
    if(!json_object_is_type(write,json_type_object)||json_object_object_length(write)!=3)return 0;
    J *offset=get(write,"offset");
    const char *data=str(write,"text");
    return ssh_write_path(str(write,"path"))&&data&&strlen(data)<=ssh_part_limit&&
        json_object_is_type(offset,json_type_int)&&json_object_get_int64(offset)>=0&&
        json_object_get_int64(offset)<=ssh_file_limit-(int64_t)strlen(data);
}

static const char *ssh_word(J *words,size_t index){
    return json_object_get_string(json_object_array_get_idx(words,index));
}

static J *ssh_data_plan(const char *path,const char *data,size_t length,int append,int checks){
    if(length>ssh_part_limit)return NULL;
    J *plan=json_object_new_object();
    if(!plan)return NULL;
    text(plan,"path",path);
    json_object_object_add(plan,"text",json_object_new_string_len(data,(int)length));
    json_object_object_add(plan,"offset",json_object_new_int(append?-1:0));
    json_object_object_add(plan,"checks",json_object_new_int(checks));
    if(!str(plan,"path")||!str(plan,"text")||!get(plan,"offset")||!get(plan,"checks")){
        json_object_put(plan);
        return NULL;
    }
    return plan;
}

/* 校验只允许引用刚写入的文件，转换成描述符上的固定操作，不转发任何尾随命令。 */
enum { ssh_size_check=1, ssh_hash_check=2 };
static int ssh_output_checks(const char *tail,const char *path){
    int checks=0;
    size_t length=strlen(path);
    tail+=strspn(tail," \t\n");
    while(*tail){
        if(!strncmp(tail,"wc -c ",6)&&!checks){
            checks=ssh_size_check;
            tail+=6;
        }else if(!strncmp(tail,"sha256sum ",10)&&!(checks&ssh_hash_check)){
            checks|=ssh_hash_check;
            tail+=10;
        }else return -1;
        tail+=strspn(tail," \t");
        if(strncmp(tail,path,length))return -1;
        tail+=length;
        tail+=strspn(tail," \t");
        if(!*tail)break;
        if(*tail=='\n'){
            tail+=strspn(tail," \t\n");
        }else if(!strncmp(tail,"&&",2)){
            tail+=2;
            tail+=strspn(tail," \t\n");
            if(!*tail)return -1;
        }else return -1;
    }
    return checks;
}

/* 只取带引号的结束词和第一个完整结束行。正文含换行、引号和替换语法也只作为数据。 */
static J *ssh_document_write(const char *command){
    const char *p=command+3;
    p+=strspn(p," \t");
    if(*p!='>')return NULL;
    int append=p[1]=='>';
    p+=1+append;
    p+=strspn(p," \t");
    char path[266];
    size_t n=strcspn(p," \t<\n");
    if(!n||n>=sizeof path)return NULL;
    memcpy(path,p,n);
    path[n]=0;
    if(!ssh_write_path(path))return NULL;
    p+=n;
    p+=strspn(p," \t");
    if(strncmp(p,"<<",2))return NULL;
    p+=2;
    p+=strspn(p," \t");
    if(*p!='\''&&*p!='"')return NULL;
    char quote=*p++;
    const char *marker=p;
    n=strspn(p,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_");
    if(!n||n>128||p[n]!=quote)return NULL;
    p+=n+1;
    p+=strspn(p," \t");
    if(*p!='\n')return NULL;
    const char *data=++p;
    for(;;){
        const char *end=strchr(p,'\n');
        size_t length=end?(size_t)(end-p):strlen(p);
        if(length==n&&!memcmp(p,marker,n)){
            int checks=ssh_output_checks(p+length,path);
            return checks<0?NULL:ssh_data_plan(path,data,(size_t)(p-data),append,checks);
        }
        if(!end)return NULL;
        p=end+1;
    }
}

/* 单一字面输出与多行数据共用相同的写入计划和回执。 */
static J *ssh_literal_write(const char *command){
    if(!command)return NULL;
    if(!strncmp(command,"cat",3))return ssh_document_write(command);
    const char *op=strchr(command,'>');
    if(!op||op==command||!strchr(" \t",op[-1]))return NULL;
    int append=op[1]=='>';
    const char *path=op+1+append;
    path+=strspn(path," \t");
    if(!ssh_write_path(path))return NULL;
    J *source=json_object_new_object();
    if(!source)return NULL;
    json_object_object_add(source,"command",json_object_new_string_len(command,(int)(op-command)));
    J *words=dc_literal_command_argv("shell",source);
    json_object_put(source);
    if(!words)return NULL;
    size_t n=json_object_array_length(words);
    const char *program=ssh_word(words,0);
    const char *data=NULL;
    int newline=0;
    if(n==3&&!strcmp(program,"printf")&&!strcmp(ssh_word(words,1),"%s"))data=ssh_word(words,2);
    if(n==2&&!strcmp(program,"echo")&&ssh_word(words,1)[0]!='-'&&!strchr(ssh_word(words,1),'\\')){
        data=ssh_word(words,1);
        newline=1;
    }
    if(n==1&&!strcmp(program,":")&&!append)data="";
    J *plan=NULL;
    if(data&&strlen(data)+newline<=ssh_part_limit){
        char bytes[ssh_part_limit+1];
        snprintf(bytes,sizeof bytes,"%s%s",data,newline?"\n":"");
        plan=ssh_data_plan(path,bytes,strlen(bytes),append,0);
    }
    json_object_put(words);
    return plan;
}

static J *ssh_write_plan(J *args){
    if(get(args,"write"))return ssh_write_valid(get(args,"write"))?json_object_get(get(args,"write")):NULL;
    return ssh_literal_write(str(args,"command"));
}

J *dc_ssh_write_risk(J *args){
    if(get(args,"upload"))return dc_authorization_scoped(args,"host-effect","registered-ssh-upload");
    J *plan=ssh_write_plan(args);
    if(!plan)return NULL;
    J *action=json_object_new_object(),*risk=NULL;
    if(action){
        text(action,"tool","ssh_exec");
        text(action,"target",str(args,"target"));
        text(action,"path",str(plan,"path"));
        risk=dc_authorization_scoped(action,"host-effect",DC_SSH_WRITE_RULE);
    }
    json_object_put(action);
    json_object_put(plan);
    return risk;
}

/* 只从同一聊天、登记版本及路径的上一条已结算回执恢复偏移。未决或失败时拒绝猜测。 */
typedef struct {
    int end, length, checks;
    char digest[65], receipt[65];
} ssh_write_cursor;

static int ssh_previous_part(dc_ssh_tool_run *run,J *host,const char *key,ssh_write_cursor *cursor){
    static const char sql[]=
        "SELECT state,exit_code,command_summary,output_sha256,ssh_spawned FROM ssh_broker_audit "
        "WHERE chat=? AND target=? AND target_revision=? AND instr(command_summary,?)>0 "
        "ORDER BY rowid DESC LIMIT 1";
    sqlite3_stmt *q=NULL;
    if(sqlite3_prepare_v2(run->turn->store->db,sql,-1,&q,NULL)!=SQLITE_OK)return 0;
    sqlite3_bind_text(q,1,run->turn->chat,-1,SQLITE_TRANSIENT);
    sqlite3_bind_text(q,2,str(host,"name"),-1,SQLITE_TRANSIENT);
    sqlite3_bind_int64(q,3,json_object_get_int64(get(host,"revision")));
    sqlite3_bind_text(q,4,key,-1,SQLITE_TRANSIENT);
    int rc=sqlite3_step(q),ok=rc==SQLITE_DONE;
    if(rc==SQLITE_ROW&&!strcmp((const char *)sqlite3_column_text(q,0),"returned")&&
       sqlite3_column_int(q,4)==1&&sqlite3_column_type(q,1)==SQLITE_INTEGER&&!sqlite3_column_int(q,1)){
        const char *summary=(const char *)sqlite3_column_text(q,2);
        const char *part=strstr(summary,key);
        const char *receipt=(const char *)sqlite3_column_text(q,3);
        int used=0;
        const char *fields=part?part+strlen(key):NULL;
        ok=receipt&&strlen(receipt)==64&&strspn(receipt,"0123456789abcdef")==64&&fields&&sscanf(fields,"%8d %5d %64[0-9a-f]%n",&cursor->end,&cursor->length,cursor->digest,&used)==3&&
            cursor->end>=cursor->length&&cursor->end<=ssh_file_limit&&cursor->length>=0&&
            cursor->length<=ssh_part_limit&&strlen(cursor->digest)==64;
        /* 旧回执只有版本行。追加时按上一块的校验选项重建完整输出摘要。 */
        if(ok&&fields[used]){
            const char *suffix=fields+used;
            ok=strlen(suffix)==2&&suffix[0]==' '&&suffix[1]>='0'&&suffix[1]<='3';
            if(ok)cursor->checks=suffix[1]-'0';
        }
        if(ok)memcpy(cursor->receipt,receipt,65);
    }
    sqlite3_finalize(q);
    return ok;
}

/* 远端仅执行固定程序。首块独占创建，后续在同一描述符上加锁、核对长度及上一块摘要。
 * 把长度、设备号、文件号和变更时间写入标准输出，下一块必须匹配已结算的输出摘要。
 * 临时根以下每一级都要禁止跟随链接，只进入本人拥有且其他用户不可修改的目录。 */
static const char ssh_writer[]=
    "/usr/bin/python3 -I -S -c 'exec(\"\"\""
    "import os,sys,stat,fcntl,hashlib,urllib.parse\\n"
    "path,pos,last,digest,receipt,prior,checks,raw=sys.argv[1:]\\n"
    "pos,last=int(pos),int(last)\\n"
    "if checks==\"7\":\\n"
    " data=sys.stdin.buffer.read(67108865)\\n"
    " if len(data)>67108864 or hashlib.sha256(data).hexdigest()!=raw: sys.exit(75)\\n"
    "else: data=urllib.parse.unquote_to_bytes(raw)\\n"
    "base=\"/tmp/\" if path.startswith(\"/tmp/\") else \"/var/tmp/\"\\n"
    "*dirs,name=path[len(base):].split(\"/\")\\n"
    "root=os.open(base,os.O_RDONLY|os.O_DIRECTORY)\\n"
    "for part in dirs:\\n"
    " child=os.open(part,os.O_RDONLY|os.O_DIRECTORY|os.O_NOFOLLOW,dir_fd=root)\\n"
    " os.close(root)\\n"
    " root=child\\n"
    " d=os.fstat(root)\\n"
    " if d.st_uid!=os.geteuid() or d.st_mode&0o022: sys.exit(73)\\n"
    "flags=os.O_RDWR|os.O_NOFOLLOW|os.O_NONBLOCK|os.O_APPEND\\n"
    "if digest==\"-\": flags|=os.O_CREAT|os.O_EXCL\\n"
    "elif not stat.S_ISREG(os.stat(name,dir_fd=root,follow_symlinks=False).st_mode): sys.exit(73)\\n"
    "fd=os.open(name,flags,0o600,dir_fd=root)\\n"
    "fcntl.flock(fd,fcntl.LOCK_EX)\\n"
    "s=os.fstat(fd)\\n"
    "if not stat.S_ISREG(s.st_mode) or s.st_nlink!=1 or s.st_uid!=os.geteuid() or s.st_mode&0o7177: sys.exit(73)\\n"
    "def version(s,mask):\\n"
    " out=\" \".join(map(str,(s.st_size,s.st_dev,s.st_ino,s.st_ctime_ns)))+chr(10)\\n"
    " if int(mask)&1: out+=str(s.st_size)+\" \"+path+chr(10)\\n"
    " if int(mask)&2:\\n"
    "  h=hashlib.sha256()\\n"
    "  for start in range(0,s.st_size,1048576):\\n"
    "   block=os.pread(fd,min(1048576,s.st_size-start),start)\\n"
    "   if len(block)!=min(1048576,s.st_size-start): sys.exit(75)\\n"
    "   h.update(block)\\n"
    "  if mask==\"7\" and h.hexdigest()!=raw: sys.exit(75)\\n"
    /* 整包无需续传，明确标出回读大小，避免把分块版本戳误报成文件长度。 */
    "  if mask==\"7\": return \"bytes=\"+str(s.st_size)+chr(10)+\"sha256=\"+h.hexdigest()+chr(10)+\"path=\"+path+chr(10)\\n"
    "  out+=h.hexdigest()+\"  \"+path+chr(10)\\n"
    " return out\\n"
    "if s.st_size!=pos: sys.exit(74)\\n"
    "if receipt!=\"-\" and hashlib.sha256(version(s,prior).encode()).hexdigest()!=receipt: sys.exit(74)\\n"
    "if digest!=\"-\" and hashlib.sha256(os.pread(fd,last,pos-last)).hexdigest()!=digest: sys.exit(74)\\n"
    "pending=memoryview(data)\\n"
    "while pending:\\n"
    " n=os.write(fd,pending)\\n"
    " if n<=0: sys.exit(75)\\n"
    " pending=pending[n:]\\n"
    "os.fsync(fd)\\n"
    "s=os.fstat(fd)\\n"
    "if s.st_size!=pos+len(data) or not os.path.samestat(s,os.stat(name,dir_fd=root,follow_symlinks=False)): sys.exit(75)\\n"
    "sys.stdout.write(version(s,checks))\\n"
    "os.close(fd)\\n"
    "\"\"\")' ";

static int ssh_write_command(dc_ssh_tool_run *run,J *host,J *plan,char command[16385],char metadata[192]){
    const char *path=str(plan,"path"),*data=str(plan,"text");
    int offset=json_object_get_int(get(plan,"offset"));
    char hash[65],key[80];
    dc_sha256(path,strlen(path),hash);
    snprintf(key,sizeof key," write:%s ",hash);
    ssh_write_cursor previous={0};
    if(!ssh_previous_part(run,host,key,&previous))return 0;
    if(offset>=0&&offset!=previous.end)return 0;
    if(offset==0&&previous.digest[0])return 0;
    size_t length=strlen(data);
    if(length>ssh_file_limit-(size_t)previous.end)return 0;
    dc_sha256(data,length,hash);
    /* 字面追加没有显式位置，重复的相邻块须改用带偏移的结构化输入。 */
    if(offset<0&&!strcmp(previous.digest,hash))return 0;
    int checks=json_object_get_int(get(plan,"checks"));
    snprintf(metadata,192,"%s%zu %zu %s %d",key,previous.end+length,length,hash,checks);
    int n=snprintf(command,16385,"%s%s %d %d %s %s %d %d '",ssh_writer,path,previous.end,previous.length,
                   previous.digest[0]?previous.digest:"-",previous.receipt[0]?previous.receipt:"-",previous.checks,checks);
    if(n<0||n>=16385)return 0;
    const char *hex="0123456789abcdef";
    for(const unsigned char *p=(const unsigned char *)data;*p;p++){
        if(n>14996)return 0;
        if(*p>=32&&*p<127&&*p!='%'&&*p!='\'')command[n++]=(char)*p;
        else{
            command[n++]='%';
            command[n++]=hex[*p>>4];
            command[n++]=hex[*p&15];
        }
    }
    command[n++]='\'';
    command[n]=0;
    return 1;
}
