/* 沿用原回归的隔离工作区、真实子分派和只拒绝的回调，旧用例单独运行。 */
#define main original_workspace_approval
#include "linux_workspace_approval.c"
#undef main

static J *public_row(const char *directory,int grants,long long id){
    char request[192];
    snprintf(request,sizeof request,grants?
        "{\"op\":\"grants.list\",\"chat\":\"bound\",\"recordID\":%lld}":
        "{\"op\":\"tools.detail\",\"chat\":\"bound\",\"id\":%lld}",id);
    char *raw=dc_read_view(directory,request);
    assert(raw);
    J *reply=json_tokener_parse(raw);
    dc_free(raw);
    assert(json_object_get_boolean(get(reply,"ok")));
    J *row=get(reply,"data");
    if(grants){
        assert(json_object_array_length(row)==1);
        row=json_object_array_get_idx(row,0);
    }
    assert(json_object_get_int64(get(row,"id"))==id);
    json_object_get(row);
    json_object_put(reply);
    return row;
}

static void verify_public(const char *directory,int grants,long long grant,long long record){
    J *row=public_row(directory,grants,grants?grant:record);
    J *policy=get(row,"authorization"),*audit=get(row,"audit");
    printf("public %s grant=%lld authorization=%s audit=%s\n",grants?"grants.list":"tools.detail",
           grant,json_object_to_json_string(policy),json_object_to_json_string(audit));
    assert(json_object_get_int64(get(row,grants?"id":"grantID"))==grant);
    assert(policy&&audit);
    assert(!strcmp(str(policy,"riskClass"),"workspace-write"));
    assert(!strcmp(str(policy,"rule"),"workspace-nofollow-parent"));
    assert(!strcmp(str(policy,"via"),"host_policy")&&!strcmp(str(policy,"decision"),"allow"));
    assert(!strcmp(str(policy,"reason"),"verified_workspace_write"));
    assert(!strcmp(str(audit,"via"),"host_policy")&&!strcmp(str(audit,"approvedBy"),"Dunlin"));
    assert(json_object_get_int64(get(audit,"firstApprovedAt"))>0);
    assert(json_object_get_int64(get(audit,"firstApprovedAt"))==json_object_get_int64(get(policy,"at")));
    assert(!strstr(json_object_to_json_string(policy),"fixture-text")&&!strstr(json_object_to_json_string(audit),"fixture-text"));
    json_object_put(row);
}

int main(int argc,char **argv){
    assert(argc==4);
    setbuf(stdout,NULL);
    const char *label=argv[3];
    if(!strcmp(label,"legacy"))return original_workspace_approval(3,argv);
    int direct=!strcmp(label,"grants")||!strcmp(label,"detail");
    int old=!strcmp(label,"old"),unknown=!strcmp(label,"unknown"),forced=!strcmp(label,"forced");
    int ask=!strcmp(label,"request"),full=!strcmp(label,"fresh-full");
    assert(direct||old||unknown||forced||ask||full||!strcmp(label,"fresh-agent"));
    dc_store *store=dc_open(argv[2]);
    assert(store&&dc_add_chat(store,"bound","Bound",argv[1]));
    int fd=open(argv[1],O_RDONLY|O_DIRECTORY|O_NOFOLLOW);
    assert(fd>=0);
    ah_tool_service project={0};
    assert(dc_project_tools_open(&project,argv[1],"ask")&&dc_project_tools_bound_reads(&project,argv[1]));
    dc_hooks hooks={.approve=reject};
    dc_tool_record_run records={.store=store,.chat="bound",.run="resumed",.execution_limit=32768};
    lease session={.tool_records=&records};
    dc_file_history_run history={.store=store,.chat="bound",.run="resumed",.proposal=-1};
    dc_file_journal_v1 journal=dc_file_history_journal(&history);
    dc_project_tools_journal(&project,&journal);
    dc_observer host={.store=store,.chat="bound",.hooks=&hooks,.authorization_tools=&project,.history=&history,
        .session=&session,.require_interaction=forced,.permission_mode=ask?DUNLIN_PERMISSION_REQUEST:
        full?DUNLIN_PERMISSION_FULL_ACCESS:DUNLIN_PERMISSION_AGENT};
    const char *tool=direct?"write_file":"run_code";
    const char *raw="{\"path\":\"note.txt\",\"text\":\"fixture-text\",\"expected_sha256\":\"new\"}";
    J *args=json_tokener_parse(direct?raw:"{\"description\":\"fixture\",\"code\":\"fixture\"}");
    /* 用真实落库和准入建立提案位置，外层不启动解释器。旧批次含原提案，新批次从原消息数开始。 */
    J *checkpoint=json_tokener_parse("{\"messages\":[{\"role\":\"user\",\"content\":\"fixture\"}]}");
    J *messages=get(checkpoint,"messages");
    size_t boundary=message_count(checkpoint);
    J *message=json_tokener_parse("{\"role\":\"assistant\",\"tool_calls\":[{\"id\":\"outer\",\"type\":\"function\",\"function\":{}}]}");
    J *function=get(json_object_array_get_idx(get(message,"tool_calls"),0),"function");
    text(function,"name",tool);
    text(function,"arguments",json_object_to_json_string_ext(args,JSON_C_TO_STRING_PLAIN));
    assert(!json_object_array_add(messages,message));
    if(old)boundary=message_count(checkpoint);
    session.original=checkpoint;
    if(!direct){
#ifdef __linux__
        host.nested_recovery=boundary;
#else
        host.saved_messages=boundary;
#endif
    }
    assert(dc_tool_records_append(store,"bound",old?"prior":"resumed",checkpoint,0,&records));
    ah_tool_pipeline_v1 pipeline=dc_tool_records_pipeline(&records);
    char error[256]={0};
    J *replacement=NULL;
    if(!unknown){
        assert(pipeline.pre_execute(pipeline.ctx,"outer",tool,args,&replacement,error,sizeof error)==AH_DONE&&!replacement);
        event(&host,"tool.pre_execute","outer",5);
        assert(history.proposal==1&&!strcmp(history.call,"outer"));
        dc_tool_records_event(&records,"tool.start","outer",5);
        assert(dc_tool_records_serial_id(&records,tool));
    }
    printf("%s boundary=%zu proposal=%lld active=%d\n",label,boundary,(long long)history.proposal,
           dc_tool_records_serial_id(&records,tool)!=NULL);
    long long grant=0,record=0;
    if(direct){
        assert(approval(&host,tool,raw)==1&&reviews==0&&host.last_grant>0);
        grant=host.last_grant;
        record=count_rows(store,"SELECT id FROM tool_records WHERE call_id='outer'");
        assert(record>0&&count_rows(store,"SELECT count(*) FROM grant_risk_v2 WHERE via='host_policy'")==1);
        assert(dc_grant_end(store,grant));
        free(host.approved_arguments);
#ifdef __APPLE__
        json_object_put(host.current_risk);
#endif
    }else{
        dc_ptc_run run={.base=&project,.project=&project,.history=&history,.host=&hooks,
            .generation=dc_extensions_ptc_generation(store),.assisted=nested_assisted,.approval_context=&host};
        run.definitions=json_object_new_array();
        J *schema=project.schema(project.ctx);
        freeze(run.definitions,schema,json_object_get(schema),project_tool);
        json_object_put(schema);
        dispatch d={.run=&run,.outer=history,.deadline=clock_ms()+30000,.output=32768};
        if(unknown){d.outer.proposal=1;snprintf(d.outer.call,sizeof d.outer.call,"unlocated");}
        int manual=old||unknown||forced||ask;
        request_child(&d,"write_file",raw,manual?AH_DENIED:AH_DONE,manual);
        check_file(fd,"note.txt",manual?NULL:"fixture-text");
        assert(count_rows(store,"SELECT count(*) FROM grant_records WHERE status IN ('awaiting','issued_once')")==0);
        assert(count_rows(store,"SELECT count(*) FROM file_operations WHERE state='applied'")==!manual);
        assert(count_rows(store,"SELECT count(*) FROM grant_records WHERE status='denied'")==manual);
        dc_ptc_close(&run);
    }
    dc_tool_records_finish(&records,AH_DONE,0);
    json_object_put(checkpoint);json_object_put(args);
    dc_project_tools_close(&project);close(fd);dc_close(store);
    if(direct)verify_public(argv[2],!strcmp(label,"grants"),grant,record);
    printf("PASS %s\n",label);
    return 0;
}
