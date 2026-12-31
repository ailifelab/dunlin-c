/* 在线修改经当前宿主的专用通道办理；通道不可用时不得偷偷重试离线写入。 */
static const char *cli_inbox_help(void){
    return CLI_ORIGINAL_notice_online_messages_current_identity_e419f0d9
           CLI_ORIGINAL_help_queue_live_show_the_29de5313
           CLI_ORIGINAL_help_stdin_queue_post_queue_2366c821
           CLI_ORIGINAL_help_stdin_queue_insert_offer_0b32ddff
           CLI_ORIGINAL_help_stdin_queue_revise_replace_239ee382
           CLI_ORIGINAL_help_queue_withdraw_withdraw_pending_8619c1cd
           CLI_ORIGINAL_help_check_queue_list_and_f33872cf;
}
static Json *cli_inbox_update(const cli_desktop_target *target,const char *cmd,int count,char **args,
                              int64_t revision,int from_stdin,int *code,const char **error){
    int live=!strcmp(cmd,"queue-live"),insert=!strcmp(cmd,"queue-insert"),post=!strcmp(cmd,"queue-post");
    int edit=!strcmp(cmd,"queue-revise"),withdraw=!strcmp(cmd,"queue-withdraw");
    *code=64;*error=CLI_ORIGINAL_notice_invalid_online_queue_command_7efbd5b0;
    if(!target->expected||revision!=-1||(!live&&!insert&&!post&&!edit&&!withdraw)||
       from_stdin!=(insert||post||edit)||count!=(live?1:insert?3:post?2:4)||!cli_desktop_id(args[0])||
       (!live&&!cli_attachments_uuid(args[1]))||(insert&&!cli_attachments_hex(args[2],64))||
       ((edit||withdraw)&&(cli_desktop_number(args[2],INT64_MAX)<1||args[2][0]=='0'||
       !cli_attachments_hex(args[3],64))))return NULL;
    if(withdraw&&(!isatty(STDIN_FILENO)||!isatty(STDERR_FILENO))){
#ifdef __APPLE__
        *error=CLI_ORIGINAL_notice_queue_withdraw_requires_terminal_0b978e0a;
#endif
        return NULL;
    }
    *code=69;*error=CLI_ORIGINAL_notice_desktop_identity_unavailable_chan_1487b108;
    Json *identity=cli_desktop_identity(target);
    if(!identity)return NULL;
    const char *op=live?"queue.live":insert?"queue.insert":post?"queue.post":edit?"queue.edit":"queue.withdraw";
    Json *q=cli_attachments_request(op,args[0]),*reply=NULL,*data=NULL,*out=NULL;
    char *body=from_stdin?desktop_input(65536):NULL;
    if(from_stdin&&!body){*code=64;*error=CLI_ORIGINAL_notice_expected_bytes_stdin_58025bb0;goto done;}
    if(withdraw&&!cli_attachments_confirm(CLI_ATTACHMENTS_CANCEL,target->expected,args,NULL)){
        *code=1;*error=CLI_ORIGINAL_notice_withdrawal_declined_1f52f2ba;goto done;
    }
    if(!q||(!live&&!add_text(q,"id",args[1]))||(insert&&!add_text(q,"run",args[2]))||
       (body&&!add_text(q,"text",body))||((edit||withdraw)&&(!add_text(q,"receipt",args[2])||
        !add_text(q,"version",args[3])))||!same_identity(target,identity))goto done;
    *error=CLI_ORIGINAL_notice_online_owner_unavailable_response_7e9ff79c;
    reply=cli_desktop_command(target,"inbox",q);
    if(!reply)goto done;
    *code=1;*error=text_is(field(reply,"error"),"followup_run_changed")?
        CLI_ORIGINAL_notice_the_selected_run_ended_168a6658:
        CLI_ORIGINAL_notice_online_change_declined_check_759e3474;
    data=field(reply,"data");
    if(!json_object_get_boolean(field(reply,"ok"))||!text_is(field(data,"chat"),args[0]))goto done;
    out=json_object_new_object();
    if(!add_text(out,"identity",target->expected)||!add_text(out,"chat",args[0]))goto invalid;
    if(live){
        if(!json_object_is_type(field(data,"available"),json_type_boolean)||!copy_field(out,"available",data))
            goto invalid;
        if(json_object_get_boolean(field(data,"available"))&&
           (!cli_attachments_hex(cli_attachments_string(data,"run"),64)||!copy_field(out,"run",data)))goto invalid;
    }else{
        static const char *const states[]={"pending","withdrawn","committed",NULL};
        const char *rcpt=cli_attachments_string(data,"receipt");
        if(!text_is(field(data,"id"),args[1])||!rcpt||cli_desktop_number(rcpt,INT64_MAX)<1||
           !known_value(field(data,"state"),states)||
           !json_object_is_type(field(data,"insertRequested"),json_type_boolean)||
           !cli_attachments_hex(cli_attachments_string(data,"version"),64)||
           ((edit||withdraw)&&strcmp(rcpt,args[2]))||
           (withdraw&&!text_is(field(data,"state"),"withdrawn"))||
           (!edit&&!withdraw&&json_object_get_boolean(field(data,"insertRequested"))!=insert))goto invalid;
        if(body){
            char digest[65];
            dc_sha256(body,strlen(body),digest);
            if(!text_is(field(data,"version"),digest)){
                *error=CLI_ORIGINAL_notice_this_already_refers_changed_bd045ea8;
                goto invalid;
            }
        }
        if(!copy_field(out,"id",data)||!copy_field(out,"receipt",data)||!copy_field(out,"version",data)||
           !copy_field(out,"state",data)||!copy_field(out,"insertRequested",data))goto invalid;
    }
    *code=0;
    goto done;
invalid:
    json_object_put(out);out=NULL;
done:
    json_object_put(q);json_object_put(identity);json_object_put(reply);free(body);
    return out;
}
