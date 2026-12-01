#include "approval.h"
#include "ui.h"
typedef struct {
    LinuxClient *client;
    const char *tool,*arguments;
    int (*cancelled)(void *);void *user;
    GMutex mutex;GCond condition;
    gboolean finished;int decision;
    GtkWidget *dialog;
} Approval;
static int cancelled(Approval *a){return a->cancelled&&a->cancelled(a->user);}
static void finish(Approval *a,int decision){g_mutex_lock(&a->mutex);a->decision=decision;a->finished=TRUE;g_cond_signal(&a->condition);g_mutex_unlock(&a->mutex);}
static gboolean cancel_dialog(gpointer raw){Approval *a=raw;if(cancelled(a)||a->client->closing||a->client->pending_identity)gtk_dialog_response(GTK_DIALOG(a->dialog),GTK_RESPONSE_REJECT);return G_SOURCE_CONTINUE;}
static gboolean stage_feedback(LinuxClient *c,UiJson *review,GtkTextView *editor){
    GtkTextBuffer *buffer=gtk_text_view_get_buffer(editor);
    GtkTextIter start,end;
    gtk_text_buffer_get_bounds(buffer,&start,&end);
    char *body=gtk_text_buffer_get_text(buffer,&start,&end,FALSE);
    gboolean ok=!*body;
    if(!ok&&strlen(body)<=(size_t)json_object_get_int(ui_get(review,"feedbackLimit"))){
        UiJson *request=ui_op("plan.feedback");
        const char *fields[]={"chat","review","revision","sha256"};
        for(size_t i=0;i<G_N_ELEMENTS(fields);i++)
            json_object_object_add(request,fields[i],json_object_get(ui_get(review,fields[i])));
        json_object_object_add(request,"feedback",json_object_new_string(body));
        char *result=dc_plan_feedback_request(c->store,json_object_to_json_string_ext(request,JSON_C_TO_STRING_PLAIN));
        UiJson *reply=result?json_tokener_parse(result):NULL;
        ok=json_object_get_boolean(ui_get(reply,"ok"));
        json_object_put(reply);
        dc_free(result);
        json_object_put(request);
    }
    g_free(body);
    return ok;
}
static gboolean prompt_approval(gpointer data){
    Approval *a=data;LinuxClient *c=a->client;
    gboolean plan=!strcmp(a->tool,"exit_plan_mode");
    gboolean delegation=!strcmp(a->tool,"delegate_agent");
    gboolean path=!strcmp(a->tool,"temporary_path_access");
    if(cancelled(a)||c->closing||c->pending_identity||!c->window){finish(a,plan?-1:0);return G_SOURCE_REMOVE;}
    if(c->approval){g_timeout_add(100,prompt_approval,a);return G_SOURCE_REMOVE;}
    GtkWidget *d=gtk_dialog_new_with_buttons(plan?"审核执行计划":delegation?"允许委派这个任务？":path?"临时路径授权":"工具需要授权",c->window,
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,plan?"继续规划":"拒绝",GTK_RESPONSE_REJECT,
        plan?"批准计划":path?"仅本次任务":"仅允许这一次",GTK_RESPONSE_ACCEPT,NULL);
    if(plan)gtk_dialog_add_button(GTK_DIALOG(d),"关闭并结束本轮",GTK_RESPONSE_CLOSE);
    if(path)gtk_dialog_add_button(GTK_DIALOG(d),"本会话有效",GTK_RESPONSE_APPLY);
    gtk_window_set_default_size(GTK_WINDOW(d),540,290);gtk_dialog_set_default_response(GTK_DIALOG(d),GTK_RESPONSE_REJECT);
    GtkWidget *body=gtk_dialog_get_content_area(GTK_DIALOG(d));gtk_container_set_border_width(GTK_CONTAINER(body),16);
    UiJson *review=(plan||path)&&a->arguments?json_tokener_parse(a->arguments):NULL;
    const char *scope=ui_text(review,"scope"),*access=ui_text(review,"access");
    const char *path_note=!strcmp(scope,"directory")?"允许读写此目录及其中的文件？":
        !strcmp(access,"read")?"允许仅读取此文件？":"允许读写此文件？";
    gtk_box_pack_start(GTK_BOX(body),ui_label(plan?"执行计划中的工具操作仍按当前权限设置处理。":
        delegation?"子任务独立执行，当前回合等待结果。请核对本次任务、模型和上下文。":path?path_note:a->tool),FALSE,FALSE,6);
    GtkWidget *sc=gtk_scrolled_window_new(NULL,NULL),*text=gtk_text_view_new();gtk_text_view_set_editable(GTK_TEXT_VIEW(text),FALSE);gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(text),GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(text)),plan?ui_text(review,"plan"):path?ui_text(review,"path"):a->arguments?a->arguments:"",-1);gtk_container_add(GTK_CONTAINER(sc),text);gtk_box_pack_start(GTK_BOX(body),sc,TRUE,TRUE,6);
    GtkWidget *feedback=NULL,*status=NULL;
    int limit=json_object_get_int(ui_get(review,"feedbackLimit"));
    if(plan&&limit>0){
        GtkWidget *label=ui_label("退回反馈（可选）"),*entry_scroll=gtk_scrolled_window_new(NULL,NULL);
        feedback=gtk_text_view_new();
        gtk_widget_set_name(feedback,"plan.review.feedback");
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(feedback),GTK_WRAP_WORD_CHAR);
        gtk_label_set_mnemonic_widget(GTK_LABEL(label),feedback);
        gtk_widget_set_size_request(entry_scroll,-1,65);
        gtk_container_add(GTK_CONTAINER(entry_scroll),feedback);
        gtk_box_pack_start(GTK_BOX(body),label,FALSE,FALSE,2);
        gtk_box_pack_start(GTK_BOX(body),entry_scroll,FALSE,TRUE,2);
        status=ui_label("");
        gtk_box_pack_start(GTK_BOX(body),status,FALSE,FALSE,2);
    }
    c->approval=d;a->dialog=d;gtk_widget_show_all(d);gtk_window_present(GTK_WINDOW(d));
    guint watch=g_timeout_add(50,cancel_dialog,a);
    int decision=plan?-1:0;
    for(;;){
        int response=gtk_dialog_run(GTK_DIALOG(d));
        if(cancelled(a)||c->closing||c->pending_identity)break;
        if(plan&&response==GTK_RESPONSE_NONE)break;
        if(response==GTK_RESPONSE_REJECT&&feedback&&!stage_feedback(c,review,GTK_TEXT_VIEW(feedback))){
            char *note=g_strdup_printf("无法提交反馈。请确认当前审核仍有效，且反馈在 %d 字节内。",limit);
            gtk_label_set_text(GTK_LABEL(status),note);
            g_free(note);
            continue;
        }
        decision=0;
        if(response==GTK_RESPONSE_ACCEPT)decision=1;
        else if(path&&response==GTK_RESPONSE_APPLY)decision=2;
        else if(plan&&(response==GTK_RESPONSE_CLOSE||response==GTK_RESPONSE_DELETE_EVENT))decision=2;
        break;
    }
    g_source_remove(watch);
    json_object_put(review);
    c->approval=NULL;a->dialog=NULL;gtk_widget_destroy(d);finish(a,decision);return G_SOURCE_REMOVE;
}
int copilot_tool_approval(LinuxClient *c,const char *tool,const char *arguments,int (*cancel)(void *),void *user){
    if(!c||!tool)return 0;
    if(cancel&&cancel(user))return !strcmp(tool,"exit_plan_mode")?-1:0;
    Approval a={.client=c,.tool=tool,.arguments=arguments,.cancelled=cancel,.user=user};g_mutex_init(&a.mutex);g_cond_init(&a.condition);
    g_mutex_lock(&a.mutex);g_idle_add(prompt_approval,&a);while(!a.finished)g_cond_wait(&a.condition,&a.mutex);
    int decision=cancelled(&a)?(!strcmp(tool,"exit_plan_mode")?-1:0):a.decision;g_mutex_unlock(&a.mutex);g_cond_clear(&a.condition);g_mutex_clear(&a.mutex);return decision;
}
