#define main original_contract_main
#include "agent_contracts.c"
#undef main
static dunlin_model_status stop_short(const dunlin_model_config *config,J *messages,J *tools,
        const dunlin_model_events *events,J **answer,char *error,size_t size) {
    fixture *f=config->http->user;
    (void)events;(void)error;(void)size;(void)tools;
    unsigned n=f->requests++;
    if(n==0)*answer=progress_proposal("read-first","read_file","{\"path\":\"AI_MEMORY.md\",\"offset\":0}");
    else {
        if(n==2)progress_pending(messages,22);
        CHECK(n<=2);
        *answer=json_tokener_parse(FINAL);
    }
    return DUNLIN_MODEL_OK;
}
int main(void){
    fixture f;begin_fixture(&f,"full-natural");
    progress_fixture p={.f=&f,.mode=2};
    f.read_progress_test=&p;f.model.complete=stop_short;
    f.tools=(ah_tool_service){&f,progress_schema,progress_check,progress_call};
    turn(&f,"natural","请完整读取 AI_MEMORY.md",AH_FAILED,"model stopped without finishing the requested file pages");
    CHECK(f.requests==3&&f.reads==1&&!f.writes);end_fixture(&f);
    begin_fixture(&f,"partial");f.read_progress_test=&p;f.model.complete=stop_short;
    f.tools=(ah_tool_service){&f,progress_schema,progress_check,progress_call};
    turn(&f,"partial","不需要完整读取 AI_MEMORY.md，只看第一页",AH_DONE,"observed 7");
    CHECK(f.requests==2&&f.reads==1&&!f.writes);end_fixture(&f);
    read_progress_contracts(NULL);
}
