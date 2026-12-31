/* 归档仅在本地文件和当前身份间传递。正文不进入命令回执或任何执行、授权入口。 */
#include "dunlin/transcript.h"
#include "../../desktop/attachments.h"
#include "../../dunlin-compact/platform/random.h"
#include <sys/resource.h>

enum { CLI_TRANSCRIPT_LIMIT=8*1024*1024, CLI_TRANSCRIPT_PIPE_LIMIT=1024*1024 };

static const char *cli_transcript_help(void){
    return
        CLI_ORIGINAL_help_with_identity_back_visible_13828b54
        CLI_ORIGINAL_help_transcript_export_create_private_04db6551
        CLI_ORIGINAL_help_transcript_export_markdown_save_92c730f8
        CLI_ORIGINAL_help_transcript_preview_stdin_transcri_1c3e4884
        CLI_ORIGINAL_help_transcript_restore_stdin_transcri_e1676d0d
        CLI_ORIGINAL_help_use_regular_files_outside_6ad9390d
        CLI_ORIGINAL_help_confirm_writes_terminal_pipe_d134d756
        CLI_ORIGINAL_help_restore_needs_the_desktop_3208e1ac;
}

/* 用同一只读事务取标题和消息，避免并发修改时拼出两个版本。只读域不会自动打开
 * 附件投影，先按普通聊天读取路径初始化它。归档始终由公共接口投影。 */
static Json *cli_transcript_reader(dc_store *store,Json *request){
    if(text_is(field(request,"op"),"transcript.check"))return json_object_new_object();
    const char *chat=desktop_id_value(field(request,"chat"));
    if(!chat||!text_is(field(request,"op"),"transcript.export")||
       !dc_attachments_initialize(store,0)||
       !dc_reader_snapshot_begin(store))return NULL;
    char *raw=dc_transcript_export(store,chat);
    int ok=dc_reader_snapshot_end(store);
    Json *out=json_object_new_object();
    if(!ok||!add_text(out,"archive",raw)){json_object_put(out);out=NULL;}
    dc_free(raw);
    return out;
}

/* 用户提供的标识已通过 cli_desktop_id，不能改变只读请求的操作和结构。 */
static Json *cli_transcript_source(Json *identity,const char *source,const char *destination,int *code){
    const char *dir=json_object_get_string(field(identity,"directory"));
    const char *id=json_object_get_string(field(identity,"id"));
    char request[128];
    if(source)snprintf(request,sizeof request,"{\"op\":\"transcript.export\",\"chat\":\"%s\"}",source);
    else if(destination)snprintf(request,sizeof request,"{\"op\":\"chats.summary\",\"id\":\"%s\"}",destination);
    else strcpy(request,"{\"op\":\"transcript.check\"}");
    Json *result=desktop_response(destination?dc_read_identity_view(dir,id,request):
        dc_read_identity_domain(dir,id,request,cli_transcript_reader));
    Json *error=field(result,"error");
    if(!result||text_is(error,"identity_access_denied")||text_is(error,"identity_not_bound")||
       text_is(error,"identity_storage_error"))*code=69;
    else if(destination&&text_is(error,"chat_not_found"))return result;
    else if(source&&json_object_is_type(field(result,"archive"),json_type_string))return result;
    else if(!destination&&!source&&json_object_is_type(result,json_type_object)&&
            !json_object_object_length(result))return result;
    json_object_put(result);
    return NULL;
}

static int cli_transcript_same_file(const struct stat *a,const struct stat *b){
    return a->st_dev==b->st_dev&&a->st_ino==b->st_ino;
}

/* 逐级拒绝链接和整个桌面数据树，防止归档路径把读写带到其他身份或宿主
 * 私有文件。比较设备号和 inode 也能覆盖大小写不敏感的文件系统。 */
static int cli_transcript_parent(const cli_desktop_target *target,const char *path){
    char absolute[PATH_MAX];
    if(*path!='/'){
        if(!getcwd(absolute,sizeof absolute))return -1;
        size_t n=strlen(absolute);
        if(n+1+strlen(path)>=sizeof absolute)return -1;
        absolute[n]='/';strcpy(absolute+n+1,path);
        path=absolute;
    }
    struct stat root,here;
    if(stat(target->root,&root))return -1;
    int flags=O_RDONLY|O_NOFOLLOW|O_DIRECTORY|O_CLOEXEC;
    int dir=open("/",flags);
    const char *slash;
    while(dir>=0&&(slash=strchr(path,'/'))!=NULL){
        if(slash!=path){
            char component[NAME_MAX+1];
            size_t n=(size_t)(slash-path);
            if(n>NAME_MAX){close(dir);return -1;}
            memcpy(component,path,n);component[n]=0;
            int next=openat(dir,component,flags);
            close(dir);dir=next;
            if(dir>=0&&(fstat(dir,&here)||cli_transcript_same_file(&root,&here))){
                close(dir);return -1;
            }
        }
        path=slash+1;
    }
    return dir;
}

static char *cli_transcript_file(int dir,const char *name){
    struct stat selected,st;
    if(fstatat(dir,name,&selected,AT_SYMLINK_NOFOLLOW)||!S_ISREG(selected.st_mode))return NULL;
    int fd=openat(dir,name,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW|O_NOCTTY);
    if(fd<0)return NULL;
    char *raw=NULL;
    if(!fstat(fd,&st)&&cli_transcript_same_file(&selected,&st)&&S_ISREG(st.st_mode)&&
       st.st_nlink==1&&st.st_size>0&&st.st_size<=CLI_TRANSCRIPT_LIMIT){
        size_t size=(size_t)st.st_size,length=0;
        raw=malloc(size+1);
        while(raw&&length<=size){
            ssize_t n=read(fd,raw+length,size+1-length);
            if(n<0&&errno==EINTR)continue;
            if(n==0&&length==size&&ah_utf8_text(raw,size)){raw[size]=0;break;}
            if(n<=0||(size_t)n>size-length){free(raw);raw=NULL;break;}
            length+=(size_t)n;
        }
    }
    if(close(fd)){free(raw);return NULL;}
    return raw;
}

/* 确认期间不创建文件。先在已打开的目录完整写入私有临时文件，刷盘关闭成功
 * 才发布硬链接。即使目标刚被其他写者创建也绝不替换它。 */
static int cli_transcript_save(const cli_desktop_target *target,Json *identity,int dir,
                               const char *path,const char *name,const char *raw){
    /* 超过进程文件上限的写入会收到 SIGXFSZ，须在生成任何临时文件前拒绝。 */
    size_t size=strlen(raw),offset=0;
    struct rlimit limit;
    if(getrlimit(RLIMIT_FSIZE,&limit)||(limit.rlim_cur!=RLIM_INFINITY&&size>limit.rlim_cur))return 1;
    int now=cli_transcript_parent(target,path);
    if(now<0)return 1;
    struct stat a,b;
    int ok=!fstat(dir,&a)&&!fstat(now,&b)&&cli_transcript_same_file(&a,&b);
    close(now);
    unsigned char random[16];
    if(!ok||!ah_os_random(random,sizeof random))return 1;
    char tmp[64]=".dunlin-transcript-";
    size_t n=strlen(tmp);
    for(size_t i=0;i<sizeof random;i++)snprintf(tmp+n+2*i,3,"%02x",random[i]);
    int fd=openat(dir,tmp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if(fd<0)return 1;
    int status=1;
    if(fstat(fd,&a)){close(fd);unlinkat(dir,tmp,0);return 1;}
    ok=S_ISREG(a.st_mode)&&a.st_nlink==1&&!(a.st_mode&077);
    while(ok&&offset<size){
        ssize_t wrote=write(fd,raw+offset,size-offset);
        if(wrote<0&&errno==EINTR)continue;
        if(wrote<=0)break;
        offset+=(size_t)wrote;
    }
    ok=ok&&offset==size&&!fsync(fd);
    if(close(fd))ok=0;
    if(ok&&!same_identity(target,identity))status=69;
    if(!fstatat(dir,tmp,&b,AT_SYMLINK_NOFOLLOW)&&cli_transcript_same_file(&a,&b)){
        if(ok&&status!=69&&b.st_nlink==1&&b.st_size==(off_t)size&&linkat(dir,tmp,dir,name,0)==0)status=0;
        unlinkat(dir,tmp,0);
    }
    return status;
}

/* 管道只读正文。确认只能来自显示本次预览的终端，不能把正文末尾当作同意。 */
static int cli_transcript_terminal(int from_stdin){
    if(!isatty(STDERR_FILENO))return 0;
    if(from_stdin)return (fcntl(STDERR_FILENO,F_GETFL)&O_ACCMODE)==O_RDWR;
    struct stat in,out;
    return isatty(STDIN_FILENO)&&!fstat(STDIN_FILENO,&in)&&!fstat(STDERR_FILENO,&out)&&
           in.st_rdev==out.st_rdev;
}

/* 与 Copilot 的 TranscriptFormat.markdownContents 保持一致。只格式化已通过
 * 归档校验的可见正文，保留原文换行，不重新读取可能已变化的聊天。 */
static char *cli_transcript_markdown(const char *archive){
    Json *doc=dunlin_json_parse(archive,strlen(archive));
    if(!doc)return NULL;
    Json *rows=field(doc,"messages");
    char *text=NULL;
    size_t size=0;
    FILE *stream=open_memstream(&text,&size);
    if(!stream){json_object_put(doc);return NULL;}
    int ok=fprintf(stream,"# %s",json_object_get_string(field(doc,"title")))>=0;
    for(size_t i=0;ok&&i<json_object_array_length(rows);i++){
        Json *row=json_object_array_get_idx(rows,i),*role=field(row,"role");
        const char *label=text_is(role,"user")?"用户":text_is(role,"assistant")?"助手":NULL;
        ok=label&&fprintf(stream,"\n\n## %s\n\n%s",label,json_object_get_string(field(row,"content")))>=0;
    }
    if(fputc('\n',stream)==EOF||ferror(stream))ok=0;
    if(fclose(stream)||!ok||size>CLI_TRANSCRIPT_LIMIT){free(text);text=NULL;}
    json_object_put(doc);
    return text;
}

static int cli_transcript_confirm(Json *summary,const char *id,const char *chat,const char *path,
                                  const char *digest,int exporting,int markdown){
    const char *word=exporting?"export":"restore";
    int fd=path?STDIN_FILENO:STDERR_FILENO;
    fprintf(stderr,CLI_UI(label_identity_messages_title_a8c80802),id,exporting?"chat":CLI_UI(label_new_chat_11836096),chat,
            json_object_get_int(field(summary,"messages")));
    print_review_arguments(json_object_get_string(field(summary,"title")));
    fputs(markdown?CLI_UI(label_save_private_markdown_export_ccc6f6b8):
          exporting?CLI_UI(label_save_private_text_new_23fe95ed):CLI_UI(label_restore_local_text_from_af65db1c),stderr);
    print_review_arguments(path?path:"stdin");
    fprintf(stderr,"\nSHA-256 %s\n",digest);
    if(fflush(stderr)||ferror(stderr)||tcflush(fd,TCIFLUSH))return 0;
    fprintf(stderr,CLI_UI(label_type_confirm_cancel_75586e6a),word);
    if(fflush(stderr)||ferror(stderr))return 0;
    for(size_t i=0;;i++){
        char ch;
        if(read(fd,&ch,1)!=1)return 0;
        if(!word[i])return ch=='\n';
        if(ch!=word[i])return 0;
    }
}

static Json *cli_transcript_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                   int64_t revision,int from_stdin,int *code,const char **error){
    int markdown=!strcmp(cmd,"transcript-export-markdown");
    int exporting=markdown||!strcmp(cmd,"transcript-export"),preview=!strcmp(cmd,"transcript-preview");
    int restore=!strcmp(cmd,"transcript-restore");
    *code=64;*error=CLI_ORIGINAL_notice_invalid_transcript_command_identi_25ae48a1;
    if(!cli_desktop_id(target->expected)||revision!=-1||(!exporting&&!preview&&!restore)||
       (exporting&&from_stdin)||count!=(preview?1:2)-from_stdin||
       (!preview&&!cli_desktop_id(args[0])))return NULL;
    const char *chat=preview?NULL:args[0],*path=from_stdin?NULL:args[count-1],*name=NULL;
    if(path&&(!setting_label(path,PATH_MAX-1)||!strcmp(path,"-")||path[strlen(path)-1]=='/'))return NULL;
    Json *identity=cli_desktop_identity(target),*source=NULL,*summary=NULL,*out=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    char *input=NULL,digest[65];
    int dir=-1;
    if(!identity)goto stale;
    *code=1;*error=restore?CLI_ORIGINAL_notice_new_chat_unavailable_ff5ca56c:CLI_ORIGINAL_notice_transcript_unavailable_for_this_535f6aa5;
    source=cli_transcript_source(identity,exporting?chat:NULL,restore?chat:NULL,code);
    if(*code==69||!same_identity(target,identity))goto stale;
    if(!source)goto done;
    if(path){
        *error=CLI_ORIGINAL_notice_cannot_open_transcript_path_9937cffb;
        name=strrchr(path,'/');
        name=name?name+1:path;
        dir=cli_transcript_parent(target,path);
        if(dir<0)goto done;
    }
    const char *raw=NULL;
    if(exporting){
        struct stat st;
        *error=CLI_ORIGINAL_notice_export_requires_new_file_e9cc1c7c;
        if(!fstatat(dir,name,&st,AT_SYMLINK_NOFOLLOW)||errno!=ENOENT)goto done;
        raw=json_object_get_string(field(source,"archive"));
    }else{
        input=from_stdin?desktop_input(CLI_TRANSCRIPT_PIPE_LIMIT):cli_transcript_file(dir,name);
        if(!input){
            if(from_stdin){*code=64;*error=CLI_ORIGINAL_notice_expected_transcript_stdin_382c8e8d;}
            else *error=CLI_ORIGINAL_notice_expected_regular_transcript_file_438a6022;
            goto done;
        }
        raw=input;
    }
    *error=CLI_ORIGINAL_notice_invalid_unsupported_transcript_7e31879b;
    summary=desktop_response(dc_transcript_preview(raw));
    if(!json_object_is_type(field(summary,"title"),json_type_string)||
       !json_object_is_type(field(summary,"messages"),json_type_int))goto done;
    if(!same_identity(target,identity))goto stale;
    if(markdown){
        input=cli_transcript_markdown(raw);
        if(!input)goto done;
        raw=input;
    }
    size_t size=strlen(raw);
    dc_sha256(raw,size,digest);
    /* 提交前构造回执，避免写成功后因回执分配失败而诱导用户重试。 */
    *error=CLI_ORIGINAL_notice_cannot_prepare_transcript_result_4b5de911;
    out=json_object_new_object();
    if(!add_text(out,"identity",target->expected)||!copy_field(out,"messages",summary)||
       !add_value(out,"bytes",json_object_new_int64((int64_t)size))||!add_text(out,"sha256",digest)||
       !(preview?copy_field(out,"title",summary):add_text(out,"chat",chat)))goto done;
    if(preview){*code=0;goto done;}
    if(!cli_transcript_terminal(from_stdin)){
        *code=64;*error=CLI_ORIGINAL_notice_transcript_writes_require_confirm_47f3aa62;goto done;
    }
    if(!cli_transcript_confirm(summary,target->expected,chat,path,digest,exporting,markdown)){
        *error=CLI_ORIGINAL_notice_transcript_operation_cancelled_6f84c2b1;goto done;
    }
    if(!same_identity(target,identity))goto stale;
    if(exporting){
        *error=CLI_ORIGINAL_notice_cannot_create_new_transcript_1897ee3e;
        *code=cli_transcript_save(target,identity,dir,path,name,raw);
        if(*code==69)goto stale;
    }else{
        store=cli_desktop_acquire(target,identity,&catalog);
        if(!store||dc_identity_access_error(store,target->expected)||!same_identity(target,identity))goto stale;
        *error=CLI_ORIGINAL_notice_cannot_restore_transcript_new_d9a450d4;
        if(dc_transcript_restore(store,chat,target->expected,raw))*code=0;
    }
    goto done;
stale:
    *code=69;*error=CLI_ORIGINAL_notice_desktop_writer_unavailable_select_de37335d;
done:
    if(dir>=0)close(dir);
    dc_close(store);dc_identity_close(catalog);
    free(input);json_object_put(summary);json_object_put(source);json_object_put(identity);
    if(*code){json_object_put(out);return NULL;}
    *error=NULL;
    return out;
}
