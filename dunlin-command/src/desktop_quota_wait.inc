#ifdef __APPLE__
#include "dunlin/agent_presentation.h"
/* 与 ChatRestart.url 共用文件约定。查询只读持久票据，在线暂停交由持有写租约的宿主执行。 */
static const char *cli_quota_wait_help(void){
    return CLI_ORIGINAL_notice_quota_wait_inspect_saved_084db4d5
           CLI_ORIGINAL_help_quota_wait_pause_confirm_371b1f94;
}

/* 单独存在的恢复文件不能证明聊天还在等待。同一运行必须仍是可继续的额度结果。 */
static int cli_quota_current(cli_history_host *h,Json *ticket){
    const char *chat=cli_history_str(ticket,"chat"),*run=cli_history_str(ticket,"run");
    const char *profile=cli_history_str(ticket,"profile");
    if(!cli_history_hex(run,64)||!profile||!*profile)return 0;
    Json *rows=cli_history_get(h,"chat.outcomes",chat);
    size_t count=json_object_is_type(rows,json_type_array)?json_object_array_length(rows):0;
    Json *last=count?json_object_array_get_idx(rows,count-1):NULL;
    const char *detail=cli_history_str(last,"detail"),*original=cli_history_str(last,"originalProfileID");
    int ok=detail&&dc_agent_rate_limit(detail,strlen(detail))!=DC_AGENT_NO_RATE_LIMIT&&
        (!original||!*original||!strcmp(original,profile))&&text_is(field(last,"retryRun"),run)&&
        cli_history_flag(field(last,"canContinue"),1)&&!field(last,"retryBlocked")&&
        !json_object_get_boolean(field(last,"requiresRecovery"));
    json_object_put(rows);
    return ok;
}

/* 只投递一次。投递成功并不表示状态已改变，必须读回同一次请求的持久回执。 */
static int cli_quota_pause_live(cli_history_host *h,int dir,const char *name,const char *chat,
                                const char *run,const char *snapshot){
    unsigned char random[16];
    char id[33],buf[65537];
    if(!ah_os_random(random,sizeof random))return 0;
    for(size_t i=0;i<sizeof random;i++)snprintf(id+2*i,3,"%02x",random[i]);
    Json *q=json_object_new_object(),*reply=NULL;
    if(q&&add_text(q,"action","quotaPause")&&add_text(q,"identity",h->target->expected)&&
       copy_field(q,"epoch",h->identity)&&add_text(q,"chat",chat)&&add_text(q,"run",run)&&
       add_text(q,"snapshot",snapshot)&&add_text(q,"id",id)&&same_identity(h->target,h->identity))
        reply=cli_desktop_command(h->target,"quota.pause",q);
    json_object_put(q);
    int sent=cli_history_flag(field(reply,"ok"),1)&&cli_history_flag(field(reply,"data"),1);
    json_object_put(reply);
    if(!sent)return 0;
    for(int i=0;i<50;i++){
        usleep(50000);
        int fd=openat(dir,name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
        if(fd<0)break;
        struct stat st;
        ssize_t n=0;
        if(!fstat(fd,&st)&&S_ISREG(st.st_mode)&&st.st_uid==geteuid()&&st.st_nlink==1&&
           st.st_size>0&&st.st_size<=65536)n=read(fd,buf,sizeof buf);
        close(fd);
        if(n<=0||n!=st.st_size)break;
        Json *ticket=dunlin_json_parse(buf,(size_t)n),*quota=field(ticket,"quota");
        int match=text_is(field(ticket,"identity"),h->target->expected)&&text_is(field(ticket,"chat"),chat)&&
            text_is(field(ticket,"run"),run)&&cli_history_flag(field(ticket,"exiting"),0);
        int paused=match&&cli_history_flag(field(quota,"automatic"),0)&&text_is(field(quota,"pauseReceipt"),id);
        json_object_put(ticket);
        if(paused)return same_identity(h->target,h->identity);
        if(!match)break;
    }
    return cli_history_fail(h,69,CLI_ORIGINAL_notice_pause_not_verified_query_adf3e245);
}

static Json *cli_quota_wait_update(const cli_desktop_target *target,const char *cmd,int n,char **v,
                                   int64_t revision,int input,int *code,const char **error){
    int pause=!strcmp(cmd,"quota-wait-pause");
    *code=64;*error=CLI_ORIGINAL_notice_expected_quota_wait_interactive_6b9afe7b;
    if(!target->expected||revision>=0||input||(!pause&&strcmp(cmd,"quota-wait"))||
       n!=(pause?2:1)||!cli_desktop_id(v[0])||(pause&&(!cli_desktop_id(v[1])||!cli_history_foreground())))return NULL;
    cli_history_host h={.target=target,.code=69,.error=CLI_ORIGINAL_notice_quota_ticket_identity_unavailable_865e283a};
    cli_history_args a={.chat=v[0],.id=pause?v[1]:NULL};
    Json *session=NULL,*ticket=NULL,*out=NULL;
    char hash[65],name[96],buf[65537];
    int dir=-1,fd=-1,ok=0;
    struct stat st,now;
    h.identity=cli_desktop_identity(target);
    if(!h.identity||!(session=cli_history_session(&h,v[0])))goto done;
    const char *path=cli_history_str(h.identity,"directory");
    if(!path||(dir=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)goto done;
    dc_sha256(v[0],strlen(v[0]),hash);
    snprintf(name,sizeof name,"restart-%s.json",hash);
    out=json_object_new_object();
    if(!out||!add_text(out,"identity",target->expected)||!add_text(out,"chat",v[0]))goto done;
    fd=openat(dir,name,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if(fd<0){
        if(errno==ENOENT&&!pause)ok=add_text(out,"status","absent");
        goto done;
    }
    if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||st.st_nlink!=1||
       st.st_size<=0||st.st_size>65536||read(fd,buf,sizeof buf)!=st.st_size)goto done;
    ticket=dunlin_json_parse(buf,(size_t)st.st_size);
    if(!text_is(field(ticket,"identity"),target->expected)||!text_is(field(ticket,"chat"),v[0]))goto done;
    Json *quota=field(ticket,"quota");
    if(!quota&&!pause){ok=add_text(out,"status","absent");goto done;}
    const char *run=cli_history_str(ticket,"run");
    Json *at=field(quota,"checkAt"),*automatic=field(quota,"automatic");
    if(!cli_history_hex(run,64)||!cli_history_flag(field(ticket,"exiting"),0)||
       !cli_history_hex(cli_history_str(quota,"route"),64)||!cli_quota_current(&h,ticket)||(!json_object_is_type(at,json_type_double)&&!json_object_is_type(at,json_type_int))||
       (automatic&&!json_object_is_type(automatic,json_type_boolean))||
       !add_text(out,"run",run)||!copy_field(out,"checkAt",quota)||(automatic&&!copy_field(out,"automatic",quota)))goto done;
    if(!pause){
        int paused=cli_history_flag(automatic,0)&&cli_history_hex(cli_history_str(quota,"pauseReceipt"),32);
        ok=add_text(out,"status",paused?"paused":"saved");goto done;
    }
    /* 只清除同一次运行的自动等待，保留普通退出恢复、手动票据和额度缓存。 */
    if(strcmp(run,v[1])||!cli_history_flag(automatic,1)||!same_identity(target,h.identity)||
       !cli_history_confirm(&h,&a,CLI_UI(label_pause_automatic_continuation_with_2cbeaf8f),NULL,"pause")||
       !cli_history_foreground()||!same_identity(target,h.identity))goto done;
    dc_sha256(buf,(size_t)st.st_size,hash);
    int locked=cli_history_lock(&h);
    if(!locked&&(h.store||!same_identity(target,h.identity)))goto done;
    if((locked&&!cli_quota_current(&h,ticket))||fstatat(dir,name,&now,AT_SYMLINK_NOFOLLOW)||
       st.st_dev!=now.st_dev||st.st_ino!=now.st_ino||!add_text(out,"status","paused")||
       !add_value(out,"automatic",json_object_new_boolean(0)))goto done;
    if(locked){
        /* 确认期间原位改写不会改变 inode，删除前还要核对完整字节。 */
        char current[65];
        if(pread(fd,buf,sizeof buf,0)!=st.st_size)goto done;
        dc_sha256(buf,(size_t)st.st_size,current);
        ok=!strcmp(current,hash)&&same_identity(target,h.identity)&&unlinkat(dir,name,0)==0;
    }else ok=cli_quota_pause_live(&h,dir,name,v[0],run,hash);
done:
    if(fd>=0)close(fd);
    if(dir>=0)close(dir);
    if(ok&&!pause&&!same_identity(target,h.identity))ok=0;
    dc_close(h.store);dc_identity_close(h.catalog);
    json_object_put(ticket);json_object_put(session);json_object_put(h.identity);
    if(!ok){json_object_put(out);*code=h.code;*error=h.error;return NULL;}
    *code=0;*error=NULL;return out;
}
#endif
