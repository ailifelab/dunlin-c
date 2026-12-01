/* Actual GTK adapter; fixture responses only, no model/vault/command effects. */
#include "client.h"
#ifdef DUNLIN_APPROVAL_AFTER
#include "approval.h"
#include "ui.h"
#include <sys/stat.h>
#endif
static LinuxClient client;
static gint finished,result,own_cancel;
static int scenario;
#ifdef DUNLIN_APPROVAL_AFTER
static const char *fixture_config;
#define OWNED_FEEDBACK "保留现有审批边界。\n  Revise the workspace step.\n"
static int plan_approval(void *unused,const char *tool,const char *arguments){
 (void)unused;return copilot_tool_approval(&client,tool,arguments,NULL,NULL);
}
#endif
#define OWNED_PLAN "# Exact native plan\n\nLine two with 中文"
static int cancelled(void *p){(void)p;return g_atomic_int_get(&own_cancel);}
static gpointer worker(gpointer unused){(void)unused;
 int answer;
#ifdef DUNLIN_APPROVAL_AFTER
 if(scenario==7){
  dc_hooks hooks={.approve=plan_approval};
  char *raw=dc_run(client.store,"owned",fixture_config,"native-feedback",&hooks);
  UiJson *out=raw?json_tokener_parse(raw):NULL;
  if(strcmp(ui_text(out,"status"),"completed"))g_printerr("Desktop fixture result: %s\n",raw?raw:"(empty)");
  g_assert_cmpstr(ui_text(out,"status"),==,"completed");
  json_object_put(out);dc_free(raw);
  g_print("PASS actual GTK feedback editor retains oversized input and delivers accepted text\n");
  answer=0;
 }else if(scenario>=4)answer=copilot_tool_approval(&client,"exit_plan_mode",
     "{\"plan\":\"# Exact native plan\\n\\nLine two with 中文\"}",cancelled,NULL);
 else answer=scenario?copilot_tool_approval(&client,"fixture-effect","{\"fixture\":true}",cancelled,NULL):copilot_chat_approval(&client,"fixture-effect","{\"fixture\":true}");
#else
 answer=copilot_chat_approval(&client,"fixture-effect","{\"fixture\":true}");
#endif
 g_atomic_int_set(&result,answer);g_atomic_int_set(&finished,1);return NULL;}
static GtkTextView *find_text(GtkWidget *widget,gboolean editable){
 if(GTK_IS_TEXT_VIEW(widget)&&gtk_text_view_get_editable(GTK_TEXT_VIEW(widget))==editable)return GTK_TEXT_VIEW(widget);
 if(!GTK_IS_CONTAINER(widget))return NULL;
 GList *children=gtk_container_get_children(GTK_CONTAINER(widget));
 GtkTextView *found=NULL;
 for(GList *row=children;row&&!found;row=row->next)found=find_text(row->data,editable);
 g_list_free(children);
 return found;
}
#ifdef DUNLIN_APPROVAL_AFTER
static gboolean submit_feedback(gpointer data){
 GtkTextView *editor=data;
 g_assert_nonnull(client.approval);
 gtk_text_buffer_set_text(gtk_text_view_get_buffer(editor),OWNED_FEEDBACK,-1);
 gtk_button_clicked(GTK_BUTTON(gtk_dialog_get_widget_for_response(GTK_DIALOG(client.approval),GTK_RESPONSE_REJECT)));
 return G_SOURCE_REMOVE;
}
#endif
static gboolean cancel_pending(gpointer unused){(void)unused;
 if(!scenario)g_atomic_int_set(&client.service_cancel,1);
 else if(scenario==1)g_atomic_int_set(&own_cancel,1);
 else if(scenario==2){g_assert_nonnull(client.approval);gtk_dialog_response(GTK_DIALOG(client.approval),GTK_RESPONSE_REJECT);}
 else if(scenario==3){g_assert_nonnull(client.approval);g_atomic_int_set(&own_cancel,1);gtk_dialog_response(GTK_DIALOG(client.approval),GTK_RESPONSE_ACCEPT);}
 else {
  g_assert_cmpstr(gtk_window_get_title(GTK_WINDOW(client.approval)),==,"审核执行计划");
#ifdef DUNLIN_APPROVAL_AFTER
  if(scenario==7){
   if(!client.approval)return G_SOURCE_CONTINUE;
   GtkTextView *editor=find_text(client.approval,TRUE);g_assert_nonnull(editor);
   gchar *too_long=g_strnfill(4097,'x');
   gtk_text_buffer_set_text(gtk_text_view_get_buffer(editor),too_long,-1);g_free(too_long);
   gtk_button_clicked(GTK_BUTTON(gtk_dialog_get_widget_for_response(GTK_DIALOG(client.approval),GTK_RESPONSE_REJECT)));
   g_idle_add(submit_feedback,editor);
   return G_SOURCE_REMOVE;
  }
#endif
  GtkTextView *view=find_text(client.approval,FALSE);g_assert_nonnull(view);
  g_assert_false(gtk_text_view_get_editable(view));
  GtkTextBuffer *buffer=gtk_text_view_get_buffer(view);GtkTextIter start,end;
  gtk_text_buffer_get_bounds(buffer,&start,&end);
  char *text=gtk_text_buffer_get_text(buffer,&start,&end,FALSE);
  g_assert_cmpstr(text,==,OWNED_PLAN);g_free(text);
  int response=scenario==4?GTK_RESPONSE_ACCEPT:scenario==5?GTK_RESPONSE_REJECT:GTK_RESPONSE_CLOSE;
  GtkWidget *button=gtk_dialog_get_widget_for_response(GTK_DIALOG(client.approval),response);
  g_assert_true(GTK_IS_BUTTON(button));gtk_button_clicked(GTK_BUTTON(button));
 }
 return G_SOURCE_REMOVE;}
static gboolean deadline(gpointer unused){(void)unused;g_assert_true(g_atomic_int_get(&finished));return G_SOURCE_REMOVE;}
int main(int argc,char **argv){gtk_init(&argc,&argv);
 int count=1;
#ifdef DUNLIN_APPROVAL_AFTER
 count=7;
 const char *fixture_data=NULL;
 if(argc==5&&!strcmp(argv[1],"--data-dir")&&!strcmp(argv[3],"--plan-fixture")){
  fixture_data=argv[2];fixture_config=argv[4];count=8;
 }
#endif
 for(scenario=0;scenario<count;scenario++){
  client=(LinuxClient){0};finished=result=own_cancel=0;client.window=GTK_WINDOW(gtk_window_new(GTK_WINDOW_TOPLEVEL));gtk_widget_show(GTK_WIDGET(client.window));
#ifdef DUNLIN_APPROVAL_AFTER
  if(scenario==7){
   char *state=g_build_filename(fixture_data,"state",NULL),*work=g_build_filename(fixture_data,"work",NULL);
   g_assert_cmpint(mkdir(state,0700),==,0);g_assert_cmpint(mkdir(work,0700),==,0);
   client.store=dc_open(state);g_assert_nonnull(client.store);
   g_assert_true(dc_add_chat(client.store,"owned","Owned",work));
   g_free(state);g_free(work);
   char *raw=dc_workspace_request(client.store,"{\"op\":\"plan.set\",\"chat\":\"owned\",\"revision\":0,\"enabled\":true}");
   UiJson *reply=raw?json_tokener_parse(raw):NULL;
   g_assert_true(json_object_get_boolean(ui_get(reply,"ok")));
   json_object_put(reply);dc_free(raw);
  }
#endif
  GtkWidget *prior=NULL;if(scenario==1){prior=gtk_dialog_new();client.approval=prior;gtk_widget_show(prior);}
  GThread *thread=g_thread_new("approval-fixture",worker,NULL);g_timeout_add(100,cancel_pending,NULL);guint timer=g_timeout_add(2000,deadline,NULL);gint64 end=g_get_monotonic_time()+2*G_TIME_SPAN_SECOND;
  while(!g_atomic_int_get(&finished)&&g_get_monotonic_time()<end){while(g_main_context_iteration(NULL,FALSE)){}g_usleep(1000);}
  g_source_remove(timer);g_assert_true(g_atomic_int_get(&finished));g_assert_cmpint(g_atomic_int_get(&result),==,scenario==4?1:scenario==6?2:0);g_thread_join(thread);
  if(prior){g_assert_true(client.approval==prior);gtk_widget_destroy(prior);client.approval=NULL;}else g_assert_null(client.approval);
  gtk_widget_destroy(GTK_WIDGET(client.window));
#ifdef DUNLIN_APPROVAL_AFTER
  if(client.store)dc_close(client.store);
#endif
  g_print("PASS actual native GTK %s case %d with an owned fixture\n",scenario>=4?"plan review":"effect approval cancellation",scenario);
 }
 return 0;
}
