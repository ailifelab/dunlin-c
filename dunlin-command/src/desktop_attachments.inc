/* 只管理当前身份的待发区。单件与多文件共用同一份有序选择，已提交消息
 * 不再属于这里。在线宿主另行校验模型、图片策略和本次回合的审批。 */
#include "../../desktop/attachment_queue.h"
#include <strings.h>
#include <sys/stat.h>

static const char *cli_attachments_help(void){
    return
        CLI_ORIGINAL_help_attachments_and_queued_messages_18b85a54
        CLI_ORIGINAL_help_attachment_list_attachment_add_80c5b9f0
        CLI_ORIGINAL_help_stdin_attachment_add_stage_ad39163c
        CLI_ORIGINAL_help_attachment_preview_review_locally_144ad66f
        CLI_ORIGINAL_help_attachment_remove_interactive_c53df7e3
        CLI_ORIGINAL_help_queue_list_show_receipts_a01a573b
#ifdef __APPLE__
        CLI_ORIGINAL_help_queue_show_review_full_f4559a3c
#endif
        CLI_ORIGINAL_help_stdin_queue_add_use_b310850d
        CLI_ORIGINAL_help_queue_add_queue_attachments_de040d01
        CLI_ORIGINAL_help_stdin_queue_edit_queue_36fb6b12
        CLI_ORIGINAL_help_the_attachment_list_revision_5c2864a1;
}

typedef enum {
    CLI_ATTACHMENTS_INVALID, CLI_ATTACHMENTS_LIST, CLI_ATTACHMENTS_PREVIEW, CLI_ATTACHMENTS_TEXT,
    CLI_ATTACHMENTS_FILE, CLI_ATTACHMENTS_REMOVE, CLI_ATTACHMENTS_QUEUE,
    CLI_ATTACHMENTS_ADD, CLI_ATTACHMENTS_EDIT, CLI_ATTACHMENTS_CANCEL
} cli_attachments_action;

static int cli_attachments_hex(const char *s,size_t n){
    return s&&strlen(s)==n&&strspn(s,"0123456789abcdef")==n;
}
static int cli_attachments_uuid(const char *s){
    if(!s||strlen(s)!=36)return 0;
    for(int i=0;i<36;i++){
        if(i==8||i==13||i==18||i==23){if(s[i]!='-')return 0;}
        else if(!strchr("0123456789abcdef",s[i]))return 0;
    }
    return 1;
}
static int cli_attachments_name(const char *s){
    return s&&setting_label(s,256)&&!strpbrk(s,"/\\")&&strcmp(s,".")&&strcmp(s,"..");
}
static cli_attachments_action cli_attachments_parse(const char *cmd,int n,char **a,int input){
    if(n<1||!cli_desktop_id(a[0]))return CLI_ATTACHMENTS_INVALID;
    if(n==1&&!input&&!strcmp(cmd,"attachment-list"))return CLI_ATTACHMENTS_LIST;
    if(n==2&&!input&&!strcmp(cmd,"attachment-preview")&&cli_attachments_hex(a[1],64))return CLI_ATTACHMENTS_PREVIEW;
    if(n==1&&!input&&!strcmp(cmd,"queue-list"))return CLI_ATTACHMENTS_QUEUE;
    if(n==2&&!strcmp(cmd,"attachment-add")){
        if(input&&cli_attachments_name(a[1]))return CLI_ATTACHMENTS_TEXT;
        if(!input&&a[1][0]=='/'&&setting_label(a[1],4095)&&cli_attachments_name(strrchr(a[1],'/')+1))
            return CLI_ATTACHMENTS_FILE;
    }
    if(n==3&&!input&&!strcmp(cmd,"attachment-remove")&&
       cli_attachments_hex(a[1],32)&&cli_attachments_hex(a[2],64))return CLI_ATTACHMENTS_REMOVE;
    if(n<2||!cli_attachments_uuid(a[1]))return CLI_ATTACHMENTS_INVALID;
    if(!strcmp(cmd,"queue-add")&&((n==2&&input)||(n==3&&cli_attachments_hex(a[2],64))))
        return CLI_ATTACHMENTS_ADD;
    if(n==4&&a[2][0]!='0'&&cli_desktop_number(a[2],INT64_MAX)>0&&cli_attachments_hex(a[3],64)){
        if(input&&!strcmp(cmd,"queue-edit"))return CLI_ATTACHMENTS_EDIT;
        if(!input&&!strcmp(cmd,"queue-cancel"))return CLI_ATTACHMENTS_CANCEL;
    }
    return CLI_ATTACHMENTS_INVALID;
}

static int cli_attachments_number(Json *value,int min,int max){
    return json_object_is_type(value,json_type_int)&&json_object_get_int64(value)>=min&&
        json_object_get_int64(value)<=max;
}
static const char *cli_attachments_string(Json *row,const char *key){
    Json *v=field(row,key);
    const char *s=json_object_is_type(v,json_type_string)?json_object_get_string(v):NULL;
    return s&&text_is(v,s)?s:NULL;
}
static int cli_attachments_item(Json *item,Json *out){
    static const char *const kinds[]={"file","clipboard","screenshot",NULL};
    static const char *const keys[]={"id","name","kind","format","sha256","bytes","width","height",NULL};
    Json *format=field(item,"format");
    int png=text_is(format,"png"),text=text_is(format,"text");
    if((!png&&!text&&!text_is(format,"file"))||
       !cli_attachments_hex(cli_attachments_string(item,"id"),32)||
       !cli_attachments_hex(cli_attachments_string(item,"sha256"),64)||
       !cli_attachments_name(cli_attachments_string(item,"name"))||
       !known_value(field(item,"kind"),kinds)||
       !cli_attachments_number(field(item,"bytes"),png?1:0,text?65536:1048576)||
       !cli_attachments_number(field(item,"width"),png?1:0,png?1024:0)||
       !cli_attachments_number(field(item,"height"),png?1:0,png?1024:0))return 0;
    for(size_t i=0;keys[i];i++)if(!copy_field(out,keys[i],item))return 0;
    return 1;
}
/* 回执按十进制字符串往返，不能经浮点数丢失高位。只用原文校验版本，
 * 不将正文、预览、运行凭据或附件内容复制进输出。 */
static int cli_attachments_message(Json *item,Json *out,int64_t *last){
    const char *receipt=cli_attachments_string(item,"receipt");
    const char *text=cli_attachments_string(item,"text");
    int64_t seq=receipt?cli_desktop_number(receipt,INT64_MAX):-1;
    if(!cli_attachments_uuid(cli_attachments_string(item,"id"))||seq<=*last||*receipt=='0'||
       !cli_attachments_number(field(item,"attachmentCount"),0,65)||!text||!*text||strlen(text)>65536)return 0;
    char digest[65];
    dc_sha256(text,strlen(text),digest);
    *last=seq;
    return text_is(field(item,"version"),digest)&&copy_field(out,"id",item)&&copy_field(out,"receipt",item)&&
        copy_field(out,"version",item)&&copy_field(out,"attachmentCount",item)&&
        add_value(out,"bytes",json_object_new_int((int)strlen(text)));
}
static Json *cli_attachments_project(Json *identity,const char *chat,Json *data,int queue){
    Json *items=field(data,"items"),*single=field(data,"singleID");
    if(!json_object_is_type(items,json_type_array))return NULL;
    size_t count=json_object_array_length(items);
    if(count>(queue?256u:single?65u:64u))return NULL;
    Json *out=json_object_new_object(),*rows=json_object_new_array();
    if(!add_value(out,"items",rows)||!add_text(out,"chat",chat)||
       !add_value(out,"identity",json_object_get(field(identity,"id")))||
       !add_value(out,"count",json_object_new_int((int)count)))goto fail;
    if(queue){
        Json *head=field(data,"head");
        if(!json_object_equal(field(data,"count"),field(out,"count"))||!!head!=!!count)goto fail;
        if(count){
            Json *first=json_object_array_get_idx(items,0);
            if(!json_object_equal(field(head,"id"),field(first,"id"))||
               !json_object_equal(field(head,"text"),field(first,"text")))goto fail;
        }
    }else{
        if(!cli_attachments_hex(cli_attachments_string(data,"revision"),64)||!copy_field(out,"revision",data))goto fail;
        if(single&&(!count||!json_object_equal(single,field(json_object_array_get_idx(items,0),"id"))||
                    !copy_field(out,"singleID",data)))goto fail;
    }
    int64_t last=0;
    for(size_t i=0;i<count;i++){
        Json *item=json_object_array_get_idx(items,i),*row=json_object_new_object();
        if(!row||!(queue?cli_attachments_message(item,row,&last):cli_attachments_item(item,row))||
           row_by_id(rows,cli_attachments_string(row,"id"))||json_object_array_add(rows,row)){
            json_object_put(row);goto fail;
        }
    }
    return out;
fail:
    json_object_put(out);
    return NULL;
}

static Json *cli_attachments_request(const char *op,const char *chat){
    Json *r=json_object_new_object();
    if(add_text(r,"op",op)&&add_text(r,"chat",chat))return r;
    json_object_put(r);
    return NULL;
}
/* 只读命令绝不为查询打开写宿主。已持租约时，复用 GUI 草稿连接核对队列。 */
static Json *cli_attachments_list(Json *identity,const char *chat,int queue,dc_store *writer){
    Json *request=cli_attachments_request(queue?"chat.followups.list":"attachments.pendingList",chat);
    if(!request)return NULL;
    Json *data=NULL;
    if(writer&&queue){
        const char *raw=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        if(raw)data=reply(dc_chat_draft_request(writer,raw));
    }else data=read_desktop_data(identity,request);
    Json *out=cli_attachments_project(identity,chat,data,queue);
    json_object_put(request);json_object_put(data);
    return out;
}
static Json *cli_attachments_row(Json *snapshot,const char *id){
    return row_by_id(field(snapshot,"items"),id);
}
static int cli_attachments_match(Json *row,char **a){
    return text_is(field(row,"receipt"),a[2])&&text_is(field(row,"version"),a[3]);
}
static int cli_attachments_count(Json *snapshot){
    return json_object_get_int(field(snapshot,"count"));
}
static int cli_attachments_images(Json *snapshot){
    int n=0;
    for(int i=0;i<cli_attachments_count(snapshot);i++)
        n+=text_is(field(json_object_array_get_idx(field(snapshot,"items"),(size_t)i),"format"),"png");
    return n;
}
/* 只向本地终端显示有限前缀。截断不拆开 UTF-8 字符，控制字符不能伪造下一行提示。 */
static void cli_preview_prefix(const char *value){
    char prefix[257];
    size_t n=strlen(value);
    if(n<=256){print_review_arguments(value);return;}
    n=256;
    while(n&&((unsigned char)value[n]&0xc0)==0x80)n--;
    memcpy(prefix,value,n);prefix[n]=0;
    print_review_arguments(prefix);
    fputs(" ...",stderr);
}

static Json *cli_preview_reader(dc_store *store,Json *request){
    char scope[112];
    const char *chat=cli_attachments_string(request,"chat");
    if(!cli_desktop_id(chat)||!cli_attachments_hex(cli_attachments_string(request,field(request,"receipt")?"version":"revision"),64)||
       !dc_attachments_initialize(store,0)||
       !dc_reader_snapshot_begin(store))return NULL;
    int frozen=field(request,"receipt")!=NULL;
    Json *preview=frozen?dc_attachment_frozen_preview(store,request,scope):NULL;
    int ok=!frozen||preview;
    if(frozen&&ok){
        fputs(CLI_UI(label_queued_caption_47fd4e73),stderr);
        cli_preview_prefix(cli_attachments_string(preview,"body"));
    }
    const char *key=frozen?scope:chat;
    Json *query=!frozen?cli_attachments_request("attachments.pendingList",key):NULL;
    Json *list=query?dc_attachment_queue_request(store,query):NULL;
    Json *data=field(list,"data");
    Json *items=json_object_get(field(frozen?preview:data,"items"));
    json_object_put(preview);
    int count=json_object_get_int(field(request,"attachmentCount"));
    ok=ok&&(frozen||text_is(field(data,"revision"),cli_attachments_string(request,"revision")))&&
       json_object_is_type(items,json_type_array)&&count>0&&count<=65&&json_object_array_length(items)==(size_t)count;
    json_object_put(query);
    for(int i=0;ok&&i<count;i++){
        Json *row=json_object_array_get_idx(items,(size_t)i);
        const char *id=cli_attachments_string(row,"id");
        int single=id&&text_is(field(data,"singleID"),id);
        query=cli_attachments_request(single?"attachments.read":"attachments.readQueued",key);
        Json *meta=json_object_new_object(),*payload=NULL;
        if(cli_attachments_item(row,meta)&&add_text(query,single?"draftID":"id",id))
            payload=single?dc_attachments_request(store,query):dc_attachment_queue_request(store,query);
        Json *value=field(payload,"data");
        int text=text_is(field(row,"format"),"text");
        const char *content=cli_attachments_string(value,text?"text":"dataURL");
        ok=content&&text_is(field(value,"id"),id)&&json_object_equal(field(value,"sha256"),field(row,"sha256"));
        if(ok){
            fputs("\n  ",stderr);print_review_arguments(cli_attachments_string(row,"name"));
            fprintf(stderr,CLI_UI(label_bytes_87e0a0a3),cli_attachments_string(row,"format"),json_object_get_int(field(row,"bytes")));
            if(text_is(field(row,"format"),"png"))fprintf(stderr,CLI_UI(label_10bbf5ca),
                json_object_get_int(field(row,"width")),json_object_get_int(field(row,"height")));
            fprintf(stderr,CLI_UI(label_sha_3aa7dd63),cli_attachments_string(row,"sha256"));
            cli_preview_prefix(content);
        }
        json_object_put(meta);json_object_put(query);json_object_put(payload);
    }
    json_object_put(items);json_object_put(list);
    if(!dc_reader_snapshot_end(store)||!ok)return NULL;
    fputc('\n',stderr);
    return json_object_new_object();
}

static int cli_attachment_preview(Json *identity,const char *chat,Json *selection,Json *head){
    Json *request=cli_attachments_request("attachments.preview",chat);
    int ok=head?(copy_field(request,"id",head)&&copy_field(request,"receipt",head)&&
        copy_field(request,"version",head)&&copy_field(request,"attachmentCount",head)):
        (copy_field(request,"revision",selection)&&add_value(request,"attachmentCount",json_object_get(field(selection,"count"))));
    Json *result=ok?desktop_response(dc_read_identity_domain(cli_attachments_string(identity,"directory"),
        cli_attachments_string(identity,"id"),json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN),
        cli_preview_reader)):NULL;
    ok=json_object_is_type(result,json_type_object)&&!json_object_object_length(result)&&!ferror(stderr);
    json_object_put(result);json_object_put(request);
    return ok;
}

static int cli_attachments_file(const cli_desktop_target *target,const char *path,struct stat *info){
    return project_path(target,path)&&!lstat(path,info)&&S_ISREG(info->st_mode)&&info->st_nlink==1&&
        info->st_size>=0&&info->st_size<=1048576;
}
static int cli_attachments_unchanged(const struct stat *before,const struct stat *after){
    if(before->st_dev!=after->st_dev||before->st_ino!=after->st_ino||before->st_size!=after->st_size||
       before->st_mtime!=after->st_mtime||before->st_ctime!=after->st_ctime)return 0;
    /* 同一秒内以等长内容改写不应沿用原选择。 */
#ifdef __APPLE__
    return before->st_mtimespec.tv_nsec==after->st_mtimespec.tv_nsec&&
        before->st_ctimespec.tv_nsec==after->st_ctimespec.tv_nsec;
#else
    return before->st_mtim.tv_nsec==after->st_mtim.tv_nsec&&before->st_ctim.tv_nsec==after->st_ctim.tv_nsec;
#endif
}
static int cli_attachments_confirm(cli_attachments_action action,const char *identity,char **a,Json *selection){
    fprintf(stderr,CLI_UI(label_identity_chat_fe588d5b),identity,a[0]);
    if(action==CLI_ATTACHMENTS_FILE){
        fputs(CLI_UI(label_stage_the_selected_local_371587e3),stderr);
        print_review_arguments(strrchr(a[1],'/')+1);
        fputs(CLI_UI(label_without_sending_51b438d0),stderr);
    }else if(action==CLI_ATTACHMENTS_REMOVE)fprintf(stderr,CLI_UI(label_remove_pending_attachment_92b167d4),a[1]);
    else if(action==CLI_ATTACHMENTS_CANCEL)fprintf(stderr,CLI_UI(label_withdraw_queued_message_and_8fccc06b),a[1]);
    else fprintf(stderr,CLI_UI(label_queue_attachments_including_image_b82115db),
                 cli_attachments_count(selection),cli_attachments_images(selection));
    return apply_confirmed();
}

/* 文件只能由终端明确选择。调用桌面文件入口重新核对常规文件、长度、
 * 内容和读取期间的变化。管道文本只用空的单件槽，不覆盖粘贴或截屏。 */
static Json *cli_attachments_change(dc_store *store,Json *identity,cli_attachments_action action,
                                    char **a,const char *body,Json *before){
    Json *request=NULL,*response=NULL,*out=NULL;
    int remove=action==CLI_ATTACHMENTS_REMOVE,single=text_is(field(before,"singleID"),a[1]);
    const char *id=a[1],*name=a[1];
    if(action==CLI_ATTACHMENTS_TEXT){
        if(field(before,"singleID"))goto done;
        response=desktop_response(dc_attachment_stage(store,a[0],NULL,name,"clipboard",2,body,strlen(body)));
    }else{
        if(remove){
            if(!text_is(field(before,"revision"),a[2])||!cli_attachments_row(before,id))goto done;
            request=cli_attachments_request(single?"attachments.remove":"attachments.removeQueued",a[0]);
            if(!add_text(request,single?"expectedID":"id",id)||(!single&&!add_text(request,"revision",a[2])))goto done;
        }else{
            name=strrchr(a[1],'/')+1;
            const char *suffix=strrchr(name,'.');
            request=cli_attachments_request("attachments.queueFile",a[0]);
            if(!add_text(request,"path",a[1])||!add_text(request,"format",suffix&&!strcasecmp(suffix,".png")?"png":"file"))goto done;
        }
        const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
        if(wire)response=desktop_response(dc_workspace_request(store,wire));
    }
    if(!json_object_is_type(field(response,"ok"),json_type_boolean)||!json_object_get_boolean(field(response,"ok")))goto done;
    out=cli_attachments_list(identity,a[0],0,store);
    if(!out||cli_attachments_count(out)!=cli_attachments_count(before)+(remove?-1:1))goto failed;
    if(remove){
        if(cli_attachments_row(out,id)||!add_text(out,"removed",id))goto failed;
    }else{
        Json *saved=field(response,"data");
        id=cli_attachments_string(saved,"id");
        if(!cli_attachments_hex(id,32)||cli_attachments_row(before,id)||
           !text_is(field(saved,"name"),name)||!add_text(out,"added",id))goto failed;
        Json *item=cli_attachments_row(out,id);
        if(!item||!json_object_equal(field(item,"sha256"),field(saved,"sha256")))goto failed;
        if(body){
            char digest[65];
            dc_sha256(body,strlen(body),digest);
            if(!text_is(field(out,"singleID"),id)||!text_is(field(item,"sha256"),digest))goto failed;
        }
    }
    goto done;
failed:
    json_object_put(out);out=NULL;
done:
    json_object_put(request);json_object_put(response);
    return out;
}

/* 只接受上面的已校验快照。读接口的 revision 在排队接口中名为
 * attachmentRevision，不能从删掉私有字段后的结果重新计算摘要。 */
static int cli_attachments_freeze(Json *request,Json *selection){
    if(!selection||!cli_attachments_count(selection))return 0;
    Json *ids=json_object_new_array(),*items=field(selection,"items");
    if(!add_value(request,"attachmentIDs",ids)||
       !add_value(request,"attachmentRevision",json_object_get(field(selection,"revision"))))return 0;
    for(int i=0;i<cli_attachments_count(selection);i++){
        Json *id=json_object_get(field(json_object_array_get_idx(items,(size_t)i),"id"));
        if(!id||json_object_array_add(ids,id)){json_object_put(id);return 0;}
    }
    return 1;
}

/* 入队、编辑和撤回只提交一次。即使服务确认了相同 UUID 的旧请求，
 * 已经不在待发区的项也不能报告成新排队，更不能换一个 ID 再次派发。 */
static Json *cli_attachments_enqueue(dc_store *store,Json *identity,cli_attachments_action action,
                                    char **a,const char *body,Json *selection,const char **error){
    int add=action==CLI_ATTACHMENTS_ADD,cancel=action==CLI_ATTACHMENTS_CANCEL;
    const char *op=add?"chat.followups.enqueue":cancel?"chat.followups.withdraw":"chat.followups.edit";
    Json *request=cli_attachments_request(op,a[0]),*data=NULL,*out=NULL;
    Json *before=cli_attachments_list(identity,a[0],1,store);
    Json *old=cli_attachments_row(before,a[1]);
    if(!before||!add_text(request,"id",a[1]))goto done;
    if(!add&&(!cli_attachments_match(old,a)||!add_text(request,"receipt",a[2])||
             (!cancel&&!add_text(request,"version",a[3]))))goto done;
    if(!cancel&&!add_text(request,"text",body?body:""))goto done;
    if(selection&&!cli_attachments_freeze(request,selection))goto done;
    const char *wire=json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN);
    if(!wire)goto done;
    *error=CLI_ORIGINAL_notice_queue_change_unconfirmed_check_6c5c52fb;
    data=reply(dc_chat_draft_request(store,wire));
    if(!data)goto done;
    out=cli_attachments_project(identity,a[0],data,1);
    if(!out)goto done;
    Json *item=cli_attachments_row(out,a[1]);
    if(!cancel&&!item){
        *error=CLI_ORIGINAL_notice_submission_longer_pending_check_948aad23;
        goto failed;
    }
    if(cli_attachments_count(out)!=cli_attachments_count(before)+(cancel?-1:add&&!old?1:0))goto failed;
    if(cancel){
        if(item||!add_text(out,"withdrawn",a[1]))goto failed;
    }else{
        if(old&&!json_object_equal(field(item,"receipt"),field(old,"receipt")))goto failed;
        if(add&&old){
            if(!json_object_equal(old,item))goto failed;
        }else if(body){
            char digest[65];
            dc_sha256(body,strlen(body),digest);
            if(!text_is(field(item,"version"),digest))goto failed;
        }
        int count=add?cli_attachments_count(selection):json_object_get_int(field(old,"attachmentCount"));
        if(json_object_get_int(field(item,"attachmentCount"))!=count||!add_text(out,"id",a[1]))goto failed;
        if(selection){
            Json *left=cli_attachments_list(identity,a[0],0,store);
            int empty=left&&!cli_attachments_count(left);
            json_object_put(left);
            if(!empty)goto failed;
        }
    }
    goto done;
failed:
    json_object_put(out);out=NULL;
done:
    json_object_put(request);json_object_put(before);json_object_put(data);
    return out;
}

#ifdef __APPLE__
static Json *cli_queue_private_data(Json *identity,const char *chat){
    Json *query=cli_attachments_request("chat.followups.list",chat);
    const char *wire=query?json_object_to_json_string_ext(query,JSON_C_TO_STRING_PLAIN):NULL;
    const char *dir=cli_attachments_string(identity,"directory"),*user=cli_attachments_string(identity,"id");
    Json *data=wire&&dir&&user?reply(dc_read_identity_view(dir,user,wire)):NULL;
    json_object_put(query);
    return data;
}
/* 私密正文只写入提问的同一终端。用户决定期间允许其他客户端编辑，
 * 因此确认后重新取完整快照并核对身份、回执与正文摘要。 */
static Json *cli_queue_show(const cli_desktop_target *target,Json *identity,char **a){
    struct stat input,output;
    if(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO)||fstat(STDIN_FILENO,&input)||
       fstat(STDERR_FILENO,&output)||input.st_rdev!=output.st_rdev)return NULL;
    Json *initial=cli_queue_private_data(identity,a[0]);
    Json *before=cli_attachments_project(identity,a[0],initial,1);
    json_object_put(initial);
    int match=cli_attachments_match(cli_attachments_row(before,a[1]),a);
    json_object_put(before);
    if(!match||!same_identity(target,identity))return NULL;
    fprintf(stderr,CLI_UI(label_identity_chat_message_receipt_b79d8a29),target->expected,a[0],a[1],a[2],a[3]);
    if(ferror(stderr)||!apply_confirmed()||ferror(stderr)||!same_identity(target,identity))return NULL;
    Json *data=cli_queue_private_data(identity,a[0]);
    Json *summary=cli_attachments_project(identity,a[0],data,1);
    Json *row=cli_attachments_row(summary,a[1]),*out=NULL;
    const char *text=cli_attachments_string(cli_attachments_row(data,a[1]),"text");
    if(text&&cli_attachments_match(row,a)&&same_identity(target,identity)){
        fputs(CLI_UI(label_queued_text_2e84f813),stderr);
        print_review_arguments(text);
        fputc('\n',stderr);
        if(!fflush(stderr)&&!ferror(stderr))out=json_object_get(row);
    }
    json_object_put(summary);json_object_put(data);
    return out;
}
#endif

static Json *cli_attachments_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                                    int64_t revision,int from_stdin,int *code,const char **error){
    *code=64;*error=CLI_ORIGINAL_notice_use_identity_valid_attachment_8c5eff75;
    if(!cli_desktop_id(target->expected)||revision!=-1)return NULL;
#ifdef __APPLE__
    if(!strcmp(cmd,"queue-show")){
        if(from_stdin||count!=4||!cli_desktop_id(args[0])||!cli_attachments_uuid(args[1])||
           args[2][0]=='0'||cli_desktop_number(args[2],INT64_MAX)<1||!cli_attachments_hex(args[3],64))return NULL;
        Json *identity=cli_desktop_identity(target);
        Json *row=identity?cli_queue_show(target,identity,args):NULL;
        *code=!identity||!same_identity(target,identity)?69:row?0:1;
        if(*code){json_object_put(row);row=NULL;}
        *error=CLI_ORIGINAL_notice_private_review_declined_unavailab_b59b3a40;
        json_object_put(identity);
        return row;
    }
#endif
    cli_attachments_action action=cli_attachments_parse(cmd,count,args,from_stdin);
    if(action==CLI_ATTACHMENTS_INVALID)return NULL;
    int queue=action==CLI_ATTACHMENTS_QUEUE||action==CLI_ATTACHMENTS_ADD||
        action==CLI_ATTACHMENTS_EDIT||action==CLI_ATTACHMENTS_CANCEL;
    int freeze=action==CLI_ATTACHMENTS_ADD&&count==3;
    int confirm=action==CLI_ATTACHMENTS_FILE||action==CLI_ATTACHMENTS_REMOVE||
        action==CLI_ATTACHMENTS_CANCEL||(freeze&&!from_stdin);
    if(confirm&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
        *error=CLI_ORIGINAL_notice_this_attachment_queue_change_53868093;return NULL;
    }
    Json *identity=cli_desktop_identity(target),*before=NULL,*out=NULL,*draft=NULL;
    dc_identity_catalog *catalog=NULL;
    dc_store *store=NULL;
    char *body=NULL;
    struct stat file={0};
    *code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_unavail_ad1ebda1;
    if(!identity)return NULL;
    if(from_stdin&&!(body=desktop_input(65536))){
        *code=64;*error=CLI_ORIGINAL_notice_expected_nonempty_non_terminal_994dff73;goto done;
    }
    *code=1;*error=CLI_ORIGINAL_notice_pending_items_unavailable_check_1df2722a;
    if(action==CLI_ATTACHMENTS_PREVIEW){
        *error=CLI_ORIGINAL_notice_terminal_unavailable_selection_ch_1dec4258;
        before=cli_attachments_list(identity,args[0],0,NULL);
        if(isatty(STDERR_FILENO)&&text_is(field(before,"revision"),args[1])&&
           cli_attachments_count(before)&&cli_attachment_preview(identity,args[0],before,NULL))
            out=json_object_get(before);
        goto done;
    }
    if(action==CLI_ATTACHMENTS_LIST||action==CLI_ATTACHMENTS_QUEUE){
        out=cli_attachments_list(identity,args[0],queue,NULL);
        goto done;
    }
    if(action==CLI_ATTACHMENTS_FILE&&!cli_attachments_file(target,args[1],&file)){
        *error=CLI_ORIGINAL_notice_select_one_regular_file_08073d6f;goto done;
    }
    if(freeze){
        before=cli_attachments_list(identity,args[0],0,NULL);
        if(!before)goto done;
        if(!text_is(field(before,"revision"),args[2])||!cli_attachments_count(before)){
            *error=CLI_ORIGINAL_notice_attachment_selection_empty_change_607e2ea8;goto done;
        }
        if(from_stdin&&cli_attachments_images(before)){
            *error=CLI_ORIGINAL_notice_queue_images_interactively_withou_553b4400;goto done;
        }
    }
    if(confirm&&!cli_attachments_confirm(action,target->expected,args,before)){
        *error=CLI_ORIGINAL_notice_attachment_queue_change_declined_542436cc;goto done;
    }
    /* 管道和终端都在租约外等待。取得身份锁后先排除未结授权，再打开会做
     * 启动恢复的桌面写宿主。写入前在双租约下重新核对选择和可编辑状态。 */
    *code=69;*error=CLI_ORIGINAL_notice_desktop_writer_unavailable_select_de37335d;
    if(!acquire_identity(target,identity,&catalog))goto done;
    draft=draft_snapshot(identity,args[0],1);
    if(!draft){*code=1;*error=CLI_ORIGINAL_notice_chat_unavailable_not_idle_364d66c4;goto done;}
    store=acquire_store(identity);
    if(!store)goto done;
    *code=1;*error=CLI_ORIGINAL_notice_chat_unavailable_not_idle_364d66c4;
    json_object_put(draft);draft=draft_snapshot(identity,args[0],1);
    if(!draft)goto done;
    if(!queue||freeze){
        json_object_put(before);before=cli_attachments_list(identity,args[0],0,store);
        if(!before||(freeze&&(!text_is(field(before,"revision"),args[2])||!cli_attachments_count(before)))){
            *error=CLI_ORIGINAL_notice_attachment_selection_changed_refr_c5660a8c;goto done;
        }
    }
    if(action==CLI_ATTACHMENTS_FILE){
        struct stat now;
        if(!cli_attachments_file(target,args[1],&now)||!cli_attachments_unchanged(&file,&now)){
            *error=CLI_ORIGINAL_notice_selected_file_changed_choose_411da5c9;goto done;
        }
    }
    if(queue){
        *error=CLI_ORIGINAL_notice_queue_item_changed_refresh_8f4a9db6;
        out=cli_attachments_enqueue(store,identity,action,args,body,before,error);
    }else{
        *error=CLI_ORIGINAL_notice_attachment_change_unconfirmed_che_4ac65583;
        out=cli_attachments_change(store,identity,action,args,body,before);
    }
done:
    if(!same_identity(target,identity)){
        json_object_put(out);out=NULL;*code=69;*error=CLI_ORIGINAL_notice_selected_desktop_identity_changed_f4a78bd1;
    }else if(out)*code=0;
    dc_close(store);dc_identity_close(catalog);
    free(body);
    json_object_put(identity);json_object_put(before);json_object_put(draft);
    return out;
}
