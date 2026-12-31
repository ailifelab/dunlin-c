/* --identity 只核对当前主体。首次发送把用户选中的内容版本与目标模型、会话绑定；
 * 原请求不明确时按请求号查询，不得用新请求号重发已提交的内容。 */
#include "../../modules/native_task_service/delivery.h"

static int cli_delivery_confirm(Json *identity,Json *binding,Json *selection,Json *head,const char *chat,const char *prompt){
    int count=head?json_object_get_int(field(head,"attachmentCount")):cli_attachments_count(selection);
    if(!count)return 1;
    if(!head){
        Json *rows=field(selection,"items");
        int files=0;
        for(int i=0;i<count;i++)
            if(!text_is(field(json_object_array_get_idx(rows,(size_t)i),"format"),"text"))files++;
        /* 显式选中的纯文本不重复询问；图片、二进制文件和冻结附件须核对上传。 */
        if(!files)return 1;
    }
    /* 正文可能占用 stdin。仅从显示审核信息的同一终端读取答复，不接收管道剩余数据。 */
    char path[PATH_MAX];
    struct stat shown,opened;
    if(!isatty(STDERR_FILENO)||ttyname_r(STDERR_FILENO,path,sizeof path)||fstat(STDERR_FILENO,&shown))return 0;
    int fd=open(path,O_RDONLY|O_NOCTTY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0)return 0;
    if(!isatty(fd)||fstat(fd,&opened)||shown.st_rdev!=opened.st_rdev){close(fd);return 0;}
    FILE *input=fdopen(fd,"r");
    if(!input){close(fd);return 0;}
    fprintf(stderr,CLI_UI(label_identity_chat_send_attachment_c29581b2),
        json_object_get_string(field(identity,"id")),chat,count);
    print_review_arguments(json_object_get_string(field(binding,"model")));
    if(!head){fputs(CLI_UI(label_caption_d9a9e287),stderr);cli_preview_prefix(prompt);}
    int ok=cli_attachment_preview(identity,chat,selection,head);
    if(ok){
        char answer[16];
        fputs(CLI_UI(label_upload_this_selection_cfde3b6f),stderr);
        ok=!fflush(stderr)&&!ferror(stderr)&&fgets(answer,sizeof answer,input)&&
            (!strcmp(answer,"y\n")||!strcmp(answer,"yes\n"));
    }
    fclose(input);
    return ok;
}
Json *cli_desktop_delivery(const cli_desktop_target *target,int queue,int count,char **args,
                           int from_stdin,int terminal,int ptc,int persistent,int *code,const char **error){
    int required=queue?5:from_stdin?3:4;
    *code=64;*error=CLI_ORIGINAL_notice_expected_attachment_send_queue_42853aad;
    if(!target->expected||(queue&&from_stdin)||(count!=required&&count!=required+1)||
       !cli_desktop_id(args[0])||!*args[1]||strlen(args[1])>128||
       args[1][strspn(args[1],"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")])return NULL;
    const char *tools=count>required?args[required]:(terminal==CLI_REVIEW_CHAT?"ask":"none");
    if((strcmp(tools,"ask")&&strcmp(tools,"none"))||(terminal&&strcmp(tools,"ask")))return NULL;
    if(queue?(!cli_attachments_uuid(args[2])||cli_desktop_number(args[3],INT64_MAX)<1||
              !cli_attachments_hex(args[4],64)):!cli_attachments_hex(args[2],64))return NULL;
    const char *chat=args[0];
    Json *identity=cli_desktop_identity(target),*selection=NULL,*binding=NULL,*config=NULL,*query=NULL,*params=NULL,*out=NULL;
    char *body=NULL;
    *code=69;*error=CLI_ORIGINAL_notice_desktop_identity_unavailable_chan_1487b108;
    if(!identity)return NULL;
    if(from_stdin)body=desktop_input(65536);
    const char *prompt=queue?"[queued]":from_stdin?body:args[3];
    if(!prompt||!*prompt||strlen(prompt)>65536||!prompt[strspn(prompt," \r\n\t")]||
       !ah_utf8_text(prompt,strlen(prompt))){
        *code=64;*error=CLI_ORIGINAL_notice_expected_nonempty_caption_bytes_8b533867;goto done;
    }
    *code=1;*error=CLI_ORIGINAL_notice_selection_missing_changed_refresh_c978668d;
    selection=cli_attachments_list(identity,chat,queue,NULL);
    if(!selection||!cli_attachments_count(selection))goto done;
    Json *head=queue?json_object_array_get_idx(field(selection,"items"),0):NULL;
    if(queue?(!head||!text_is(field(head,"id"),args[2])||!text_is(field(head,"receipt"),args[3])||
              !text_is(field(head,"version"),args[4])):!text_is(field(selection,"revision"),args[2]))goto done;
    query=cli_attachments_request("native.followup.basis",chat);
    binding=query?read_desktop_data(identity,query):NULL;
    json_object_put(query);query=json_object_new_object();
    if(add_text(query,"op","config.list"))config=read_desktop_data(identity,query);
    char token[66];
    *error=CLI_ORIGINAL_notice_chat_model_unavailable_review_d73e92fd;
    if(!cli_desktop_id(json_object_get_string(field(binding,"model")))||
       !json_object_is_type(field(config,"revision"),json_type_int)||
       !row_by_id(field(config,"models"),json_object_get_string(field(binding,"model")))||
       !dc_delivery_token(token,chat,json_object_get_string(field(binding,"basis")),
          json_object_get_int64(field(config,"revision")),queue?args[4]:args[2],
          queue?args[2]:NULL,queue?args[3]:NULL))goto done;
    if(!cli_delivery_confirm(identity,binding,selection,head,chat,prompt)){
        *error=CLI_ORIGINAL_notice_upload_declined_review_unavailabl_0dd1b39c;goto done;
    }
    params=json_object_new_object();
    *error=CLI_ORIGINAL_notice_cannot_prepare_delivery_52da2e4d;
    if(!add_text(params,"chat_id",chat)||!add_text(params,"request_id",args[1])||
       !add_text(params,"prompt",prompt)||!add_text(params,"tools",tools)||
       !add_text(params,"delivery",token)||(terminal&&!add_text(params,"approval",terminal==CLI_REVIEW_CHAT?"saved":"terminal"))||
       (ptc&&!add_value(params,"ptc_only",json_object_new_boolean(1)))||
       (persistent&&!add_value(params,"persistent_shell",json_object_new_boolean(1))))goto done;
    *code=69;*error=CLI_ORIGINAL_notice_owner_unavailable_identity_change_3ec4aaf2;
    if(!same_identity(target,identity))goto done;
    out=cli_desktop_command(target,"followup",params);
    if(out)*code=json_object_get_boolean(field(out,"ok"))?0:1;
done:
    json_object_put(params);json_object_put(identity);json_object_put(selection);
    json_object_put(config);json_object_put(query);json_object_put(binding);free(body);return out;
}
