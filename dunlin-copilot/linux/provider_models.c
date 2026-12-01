#include "provider_models.h"
#include "settings.h"
#include "deepseek.h"
#include "ui.h"
#include <string.h>
typedef UiJson J;
static size_t count(J *a){return json_object_is_type(a,json_type_array)?json_object_array_length(a):0;}
static J *find(J *a,const char *id){for(size_t i=0;i<count(a);i++){J *v=json_object_array_get_idx(a,i);if(!g_strcmp0(ui_text(v,"id"),id))return v;}return NULL;}
static J *copy(J *v){return v?json_tokener_parse(json_object_to_json_string_ext(v,JSON_C_TO_STRING_PLAIN)):json_object_new_object();}
static void field(J *to,const char *key,J *from){J *v=ui_get(from,key);if(v)json_object_object_add(to,key,json_object_get(v));else json_object_object_del(to,key);}
static gboolean visible(J *m){J *v=ui_get(m,"chatVisible");return !v||json_object_get_boolean(v);}
typedef struct {
 LinuxClient *c;gint refs,stopped;gboolean closed,working;char *directory;J *base,*provider,*inventory;
 GtkWidget *dialog,*rows,*notice,*save,*refresh,*search;GHashTable *selected,*batch_ids;GCallback edit;gpointer edit_data;
} Inventory;
static void retain(Inventory *u){g_atomic_int_inc(&u->refs);}
static void release(Inventory *u){if(!g_atomic_int_dec_and_test(&u->refs))return;json_object_put(u->base);json_object_put(u->provider);json_object_put(u->inventory);g_hash_table_destroy(u->selected);g_free(u->directory);g_free(u);}
static void selection(GtkToggleButton *b,Inventory *u){const char *id=g_object_get_data(G_OBJECT(b),"model-id");if(gtk_toggle_button_get_active(b))g_hash_table_add(u->selected,g_strdup(id));else g_hash_table_remove(u->selected,id);if(u->batch_ids){J *models=ui_get(u->base,"models");for(size_t i=0;i<count(models);i++){J *m=json_object_array_get_idx(models,i);if(!g_strcmp0(ui_text(m,"providerID"),ui_text(u->provider,"id"))&&!g_strcmp0(ui_text(m,"model"),id)){if(gtk_toggle_button_get_active(b))g_hash_table_add(u->batch_ids,g_strdup(ui_text(m,"id")));else g_hash_table_remove(u->batch_ids,ui_text(m,"id"));}}}}
static void append_choice(Inventory *u,const char *id,const char *name,gboolean compatible){
 GtkWidget *b=gtk_check_button_new_with_label(name&&*name?name:id);gtk_widget_set_tooltip_text(b,compatible?id:"当前客户端尚不兼容此模型；已有选择可取消。");gtk_widget_set_sensitive(b,compatible||g_hash_table_contains(u->selected,id));gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b),g_hash_table_contains(u->selected,id));g_object_set_data_full(G_OBJECT(b),"model-id",g_strdup(id),g_free);g_signal_connect(b,"toggled",G_CALLBACK(selection),u);GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);gtk_box_pack_start(GTK_BOX(row),b,TRUE,TRUE,0);g_object_set_data(G_OBJECT(row),"model-choice",b);
 if(u->edit){J *models=ui_get(u->base,"models");for(size_t i=0;i<count(models);i++){J *m=json_object_array_get_idx(models,i);if(!g_strcmp0(ui_text(m,"providerID"),ui_text(u->provider,"id"))&&!g_strcmp0(ui_text(m,"model"),id)){GtkWidget *edit=ui_button(row,"参数…",u->edit,u->edit_data);g_object_set_data_full(G_OBJECT(edit),"row-id",g_strdup(ui_text(m,"id")),g_free);break;}}}
 gtk_box_pack_start(GTK_BOX(u->rows),row,FALSE,FALSE,3);
}
static void filter_choices(GtkEditable *entry,Inventory *u){
 const char *text=gtk_entry_get_text(GTK_ENTRY(entry));gchar *needle=g_utf8_casefold(text,-1);GList *rows=gtk_container_get_children(GTK_CONTAINER(u->rows));for(GList *it=rows;it;it=it->next){GtkWidget *choice=g_object_get_data(G_OBJECT(it->data),"model-choice");const char *id=g_object_get_data(G_OBJECT(choice),"model-id");const char *name=gtk_button_get_label(GTK_BUTTON(choice));gchar *hay=g_utf8_casefold(name?name:id,-1);gtk_widget_set_visible(it->data,!*needle||strstr(hay,needle)!=NULL||(id&&strstr(id,text)!=NULL));g_free(hay);}g_list_free(rows);g_free(needle);
}
static void render(Inventory *u){
 ui_clear(u->rows);GHashTable *seen=g_hash_table_new(g_str_hash,g_str_equal);
 for(size_t i=0;i<count(u->inventory);i++){J *m=json_object_array_get_idx(u->inventory,i);const char *id=ui_text(m,"id");append_choice(u,id,ui_text(m,"name"),!ui_get(m,"compatible")||json_object_get_boolean(ui_get(m,"compatible")));g_hash_table_add(seen,(void*)id);}
 J *models=ui_get(u->base,"models");for(size_t i=0;i<count(models);i++){J *m=json_object_array_get_idx(models,i);const char *id=ui_text(m,"model");if(!g_strcmp0(ui_text(m,"providerID"),ui_text(u->provider,"id"))&&!g_hash_table_contains(seen,id)){append_choice(u,id,ui_text(m,"name"),TRUE);g_hash_table_add(seen,(void*)id);}}
 g_hash_table_destroy(seen);gtk_widget_show_all(u->rows);if(u->search)filter_choices(GTK_EDITABLE(u->search),u);
}
static int cancelled(void *p){return g_atomic_int_get(&((Inventory*)p)->stopped);}
typedef struct {Inventory *ui;char *result;} Loaded;
static gboolean loaded(gpointer raw){
 Loaded *r=raw;Inventory *u=r->ui;
 if(!u->closed&&!g_strcmp0(u->directory,u->c->data_dir)){
  J *reply=r->result?json_tokener_parse(r->result):NULL;
  if(json_object_get_boolean(ui_get(reply,"ok"))){json_object_put(u->inventory);u->inventory=json_object_get(ui_get(reply,"models"));render(u);gtk_label_set_text(GTK_LABEL(u->notice),count(u->inventory)?"勾选要在聊天中显示的模型。":"没有可用模型，可在模型设置中手动添加。");}
  else if(!strcmp(ui_text(reply,"error"),"account_models_timeout"))gtk_label_set_text(GTK_LABEL(u->notice),"读取 DeepSeek 账号模型列表超时，原选择保留。请检查网络后刷新。");
  else gtk_label_set_text(GTK_LABEL(u->notice),"无法读取模型列表，原选择保留。请重试或手动添加模型。");
  json_object_put(reply);u->working=FALSE;gtk_widget_set_sensitive(u->save,TRUE);gtk_widget_set_sensitive(u->refresh,TRUE);
 }
 dc_free(r->result);release(u);g_free(r);return G_SOURCE_REMOVE;
}
static gpointer load_worker(gpointer raw){
 Inventory *u=raw;LinuxClient isolated={0};isolated.data_dir=u->directory;
 const char *mode=ui_text(u->provider,"authentication");gboolean account=!strcmp(mode,"deepseek-account")||!strcmp(mode,"kimi-account")||!strcmp(mode,"chatgpt-account");char *secret=account?NULL:copilot_provider_credential(&isolated,u->provider);J *cfg=json_object_new_object();ui_string(cfg,"base_url",ui_text(u->provider,"endpoint"));ui_string(cfg,"protocol",ui_text(u->provider,"protocolName"));const char *auth=ui_text(u->provider,"authentication");ui_string(cfg,"desktop_auth",*auth?auth:"auto");
 dc_hooks hooks={.user=u,.cancelled=cancelled};Loaded *r=g_new0(Loaded,1);r->ui=u;
 if(!strcmp(auth,"deepseek-account")||!strcmp(auth,"kimi-account")||!strcmp(auth,"chatgpt-account"))r->result=copilot_account_models(u->directory,auth,ui_text(u->provider,"credentialID"));
 else if(secret)r->result=dc_list_models(json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN),secret,&hooks);
 if(secret){for(volatile char *p=secret;*p;p++)*p=0;g_free(secret);}json_object_put(cfg);g_idle_add(loaded,r);return NULL;
}
static void refresh(GtkButton *b,Inventory *u){(void)b;if(u->working||u->closed||u->c->busy)return;u->working=TRUE;gtk_widget_set_sensitive(u->save,FALSE);gtk_widget_set_sensitive(u->refresh,FALSE);gtk_label_set_text(GTK_LABEL(u->notice),"正在读取模型列表…");retain(u);g_thread_unref(g_thread_new("provider-models",load_worker,u));}
static void link_provider(J *m,J *p){const char *keys[]={"endpoint","protocolName","authentication","credentialID","credentialRevision",NULL};for(int i=0;keys[i];i++)field(m,keys[i],p);ui_string(m,"providerID",ui_text(p,"id"));}
static void save(GtkButton *b,Inventory *u){
 (void)b;if(u->working||u->closed||u->c->busy||g_strcmp0(u->directory,u->c->data_dir))return;
 J *models=copy(ui_get(u->base,"models"));GHashTable *known=g_hash_table_new(g_str_hash,g_str_equal);
 for(size_t i=0;i<count(models);i++){J *m=json_object_array_get_idx(models,i);if(!g_strcmp0(ui_text(m,"providerID"),ui_text(u->provider,"id"))){const char *id=ui_text(m,"model");json_object_object_add(m,"chatVisible",json_object_new_boolean(g_hash_table_contains(u->selected,id)));g_hash_table_add(known,(void*)id);}}
 for(size_t i=0;i<count(u->inventory);i++){
  J *choice=json_object_array_get_idx(u->inventory,i);const char *id=ui_text(choice,"id");if(!g_hash_table_contains(u->selected,id))continue;
  if(g_hash_table_contains(known,id)){
   if(ui_get(choice,"reasoningCapabilities")||ui_get(choice,"inputModalities")||ui_get(choice,"thinkingToggleSupported"))for(size_t k=0;k<count(models);k++){
    J *existing=json_object_array_get_idx(models,k);
    if(!g_strcmp0(ui_text(existing,"providerID"),ui_text(u->provider,"id"))&&!g_strcmp0(ui_text(existing,"model"),id)){
     if(ui_get(choice,"inputModalities"))field(existing,"inputModalities",choice);
     if(ui_get(choice,"thinkingToggleSupported"))field(existing,"thinkingToggleSupported",choice);
     if(ui_get(choice,"reasoningCapabilities")){
     field(existing,"reasoningCapabilities",choice);
     const char *effort=ui_text(existing,"reasoningEffort");gboolean supported=!strcmp(effort,"default")||!*effort;
     J *caps=ui_get(choice,"reasoningCapabilities");
     for(size_t c=0;c<count(caps);c++){const char *v=json_object_get_string(json_object_array_get_idx(caps,c));if(!g_strcmp0(v,effort)||(!g_strcmp0(v,"levels")&&(!strcmp(effort,"low")||!strcmp(effort,"medium")||!strcmp(effort,"high"))))supported=TRUE;}
     if(!supported)json_object_object_del(existing,"reasoningEffort");
     }
    }
   }
   continue;
  }
  if(ui_get(choice,"compatible")&&!json_object_get_boolean(ui_get(choice,"compatible")))continue;
  J *m=json_object_new_object();char *uuid=g_uuid_string_random();ui_string(m,"id",uuid);g_free(uuid);ui_string(m,"name",ui_text(choice,"name"));ui_string(m,"model",id);link_provider(m,u->provider);json_object_object_add(m,"chatVisible",json_object_new_boolean(1));
  gint64 output=json_object_get_int64(ui_get(choice,"outputLimit")),window=json_object_get_int64(ui_get(choice,"contextLimit"));gint64 maximum=output>0?MIN(4096,output):4096;
  if(window>512){field(m,"contextLimit",choice);maximum=MIN(maximum,window-512);}field(m,"outputLimit",choice);field(m,"reasoningCapabilities",choice);field(m,"inputModalities",choice);field(m,"thinkingToggleSupported",choice);json_object_object_add(m,"maxOutput",json_object_new_int64(maximum));json_object_array_add(models,m);
 }
 g_hash_table_destroy(known);J *q=ui_op("config.save");field(q,"revision",u->base);J *providers=copy(ui_get(u->base,"providers")),*provider=find(providers,ui_text(u->provider,"id"));
 if(provider&&!*ui_text(provider,"testModel"))for(size_t i=0;i<count(u->inventory);i++){const char *id=ui_text(json_object_array_get_idx(u->inventory,i),"id");if(g_hash_table_contains(u->selected,id)){ui_string(provider,"testModel",id);break;}}
 json_object_object_add(q,"providers",providers);json_object_object_add(q,"models",models);J *result=ui_call(u->c,UI_WORKSPACE,q);
 if(result){json_object_put(u->base);u->base=json_object_get(result);gtk_label_set_text(GTK_LABEL(u->notice),"已保存。取消勾选只隐藏快捷入口，已有聊天保留。");g_object_set_data(G_OBJECT(u->c->window),"presentation.inventory.saved",GINT_TO_POINTER(1));copilot_settings_refresh(u->c);}else gtk_label_set_text(GTK_LABEL(u->notice),"保存失败；配置可能已变化或正在使用，请关闭后重新打开。");json_object_put(result);
}
static void destroyed(GtkWidget *w,Inventory *u){(void)w;u->closed=TRUE;g_atomic_int_set(&u->stopped,1);release(u);}
static void responded(GtkDialog *d,gint response,gpointer unused){(void)response;(void)unused;gtk_widget_destroy(GTK_WIDGET(d));}
void copilot_provider_models_open_from(LinuxClient *c,const char *id,GtkWidget *source){
 if(c->busy){return;}
 J *r=ui_call(c,UI_WORKSPACE,ui_op("config.list"));J *base=r,*provider=find(ui_get(base,"providers"),id);
 if(!r||!provider){json_object_put(r);return;}
 Inventory *u=g_new0(Inventory,1);u->c=c;u->refs=1;u->directory=g_strdup(c->data_dir);u->base=json_object_get(base);u->provider=copy(provider);u->selected=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
 J *models=ui_get(base,"models");for(size_t i=0;i<count(models);i++){J *m=json_object_array_get_idx(models,i);if(!g_strcmp0(ui_text(m,"providerID"),id)&&visible(m))g_hash_table_add(u->selected,g_strdup(ui_text(m,"model")));}json_object_put(r);
 u->dialog=gtk_dialog_new_with_buttons("选择聊天模型",ui_window_owner(source,c->window),GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL);gtk_window_set_default_size(GTK_WINDOW(u->dialog),620,460);GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(u->dialog));gtk_container_set_border_width(GTK_CONTAINER(area),20);gtk_box_set_spacing(GTK_BOX(area),12);gtk_box_pack_start(GTK_BOX(area),ui_label(ui_text(provider,"name")),FALSE,FALSE,0);
 u->rows=gtk_box_new(GTK_ORIENTATION_VERTICAL,4);GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);gtk_container_add(GTK_CONTAINER(scroll),u->rows);gtk_box_pack_start(GTK_BOX(area),scroll,TRUE,TRUE,0);
 u->notice=ui_label("取消勾选只隐藏快捷入口，已有聊天保留。");gtk_box_pack_start(GTK_BOX(area),u->notice,FALSE,FALSE,0);GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);gtk_box_pack_start(GTK_BOX(area),row,FALSE,FALSE,0);u->refresh=ui_button(row,"刷新模型列表",G_CALLBACK(refresh),u);u->save=ui_button(row,"保存选择",G_CALLBACK(save),u);
 g_signal_connect(u->dialog,"response",G_CALLBACK(responded),NULL);g_signal_connect(u->dialog,"destroy",G_CALLBACK(destroyed),u);render(u);gtk_widget_show_all(u->dialog);refresh(NULL,u);
}

void copilot_provider_models_open(LinuxClient *c,const char *id){copilot_provider_models_open_from(c,id,NULL);}

/* An embedded presentation of the existing inventory controller. Opening settings
 * only reads local metadata; refresh/save retain their existing explicit actions. */
GtkWidget *copilot_provider_models_view(LinuxClient *c,const char *id,GHashTable *batch_ids,GCallback edit,gpointer edit_data){
 J *base=ui_call(c,UI_WORKSPACE,ui_op("config.list")),*provider=find(ui_get(base,"providers"),id);
 if(!base||!provider){json_object_put(base);return ui_label("选择服务商后查看模型列表。");}

 Inventory *u=g_new0(Inventory,1);u->c=c;u->refs=1;u->directory=g_strdup(c->data_dir);u->base=base;u->provider=copy(provider);u->selected=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);u->batch_ids=batch_ids;u->edit=edit;u->edit_data=edit_data;if(batch_ids)g_hash_table_remove_all(batch_ids);
 J *models=ui_get(base,"models");for(size_t i=0;i<count(models);i++){J *m=json_object_array_get_idx(models,i);if(!g_strcmp0(ui_text(m,"providerID"),id)&&visible(m)){g_hash_table_add(u->selected,g_strdup(ui_text(m,"model")));if(batch_ids)g_hash_table_add(batch_ids,g_strdup(ui_text(m,"id")));}}
 GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,10);const char *auth=ui_text(provider,"authentication"),*protocol=ui_text(provider,"protocolName");const char *kind=!strcmp(auth,"deepseek-account")?"DeepSeek / DSH 账号接入 · Messages 兼容格式，非 Anthropic 服务":!strcmp(auth,"kimi-account")?"Kimi Code 账号套餐":!strcmp(auth,"chatgpt-account")?"ChatGPT / Codex 账号套餐":!strcmp(protocol,"messages")?"Messages 兼容接口":!strcmp(protocol,"responses")?"Responses 兼容接口":"Chat Completions 兼容接口";gchar *connection=g_strdup_printf("%s\n%s",ui_text(provider,"endpoint"),kind);GtkWidget *metadata=ui_label(connection);g_free(connection);gtk_style_context_add_class(gtk_widget_get_style_context(metadata),"dim-label");gtk_box_pack_start(GTK_BOX(box),metadata,FALSE,FALSE,0);u->search=gtk_search_entry_new();gtk_entry_set_placeholder_text(GTK_ENTRY(u->search),"搜索模型名称或 ID");atk_object_set_name(gtk_widget_get_accessible(u->search),"搜索模型");gtk_box_pack_start(GTK_BOX(box),u->search,FALSE,FALSE,0);
 GtkWidget *scrolled=gtk_scrolled_window_new(NULL,NULL);gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);gtk_widget_set_size_request(scrolled,-1,180);gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled),300);u->rows=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);gtk_container_add(GTK_CONTAINER(scrolled),u->rows);gtk_box_pack_start(GTK_BOX(box),scrolled,FALSE,FALSE,0);
 u->notice=ui_label(g_object_get_data(G_OBJECT(c->window),"presentation.inventory.saved")?"已保存。取消勾选只隐藏快捷入口，已有聊天保留。":"勾选要在聊天中显示的模型。取消勾选会隐藏快捷入口，已有聊天保留。");g_object_set_data(G_OBJECT(c->window),"presentation.inventory.saved",NULL);gtk_box_pack_start(GTK_BOX(box),u->notice,FALSE,FALSE,0);GtkWidget *actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);gtk_box_pack_start(GTK_BOX(box),actions,FALSE,FALSE,0);u->refresh=ui_button(actions,"刷新模型列表",G_CALLBACK(refresh),u);u->save=ui_button(actions,"保存选择",G_CALLBACK(save),u);
 g_signal_connect(u->search,"changed",G_CALLBACK(filter_choices),u);g_signal_connect(box,"destroy",G_CALLBACK(destroyed),u);render(u);return box;
}

typedef struct {LinuxClient *c;J *registry,*groups;char *directory;GtkWidget *dialog,*provider,*model,*effort,*popover,*columns[3];gboolean syncing,presenting;} Picker;
static void picker_present(Picker *);
static const char *value(GtkWidget *combo){const char *s=gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));return s?s:"";}
static char *group_key(J *m){const char *provider=ui_text(m,"providerID");return *provider?g_strconcat("provider:",provider,NULL):g_strconcat("connection:",ui_text(m,"protocolName"),":",ui_text(m,"endpoint"),NULL);}
static gboolean cap(J *m,const char *name){J *a=ui_get(m,"reasoningCapabilities");for(size_t i=0;i<count(a);i++)if(!g_strcmp0(json_object_get_string(json_object_array_get_idx(a,i)),name))return TRUE;return FALSE;}
static void model_changed(GtkComboBox *b,Picker *p){
 (void)b;if(p->syncing)return;J *m=find(ui_get(p->registry,"models"),value(p->model));gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(p->effort));gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->effort),"default","默认");int n=1;
 gboolean toggle=json_object_get_boolean(ui_get(m,"thinkingToggleSupported"))&&!strcmp(ui_text(m,"protocolName"),"chat");
 if(toggle){gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->effort),"thinking-on","开启思考");gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->effort),"thinking-off","关闭思考");n+=2;}
 const char *values[]={"none","minimal","low","medium","high","xhigh","max","ultra"};
 const char *labels[]={"关闭","最小","低","中","高","极高","最大","超高"};
 for(unsigned i=0;i<8;i++){
  gboolean legacy=i>=2&&i<=4&&cap(m,"levels"),restricted=i==1||i==5||i==7;
  gboolean protocol_ok=!restricted||!strcmp(ui_text(m,"protocolName"),"chat")||!strcmp(ui_text(m,"protocolName"),"responses");
  if(protocol_ok&&(legacy||cap(m,values[i]))){gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->effort),values[i],labels[i]);n++;}
 }
 const char *selected=ui_text(m,"reasoningEffort");if(!*selected&&toggle&&ui_get(m,"enableThinking"))selected=json_object_get_boolean(ui_get(m,"enableThinking"))?"thinking-on":"thinking-off";
 if(!gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->effort),selected)){gtk_combo_box_set_active(GTK_COMBO_BOX(p->effort),0);}
 gtk_widget_set_sensitive(p->effort,n>1);
 gtk_dialog_set_response_sensitive(GTK_DIALOG(p->dialog),GTK_RESPONSE_ACCEPT,m!=NULL);picker_present(p);
}
static void provider_changed(GtkComboBox *b,Picker *p){
 (void)b;p->syncing=TRUE;gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(p->model));J *models=ui_get(p->registry,"models");for(size_t i=0;i<count(models);i++){
 J *m=json_object_array_get_idx(models,i);char *key=group_key(m);if(visible(m)&&!strcmp(key,value(p->provider)))gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->model),ui_text(m,"id"),ui_text(m,"name"));g_free(key);}
 if(!gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->model),p->c->model_id?p->c->model_id:"")){gtk_combo_box_set_active(GTK_COMBO_BOX(p->model),0);}
 p->syncing=FALSE;model_changed(NULL,p);
}
static void picker_destroyed(GtkWidget *w,Picker *p){(void)w;if(p->popover){GtkWidget *popover=p->popover;p->popover=NULL;g_signal_handlers_disconnect_by_data(popover,p);gtk_widget_destroy(popover);}json_object_put(p->registry);json_object_put(p->groups);g_free(p->directory);g_free(p);}
static void picker_response(GtkDialog *d,gint response,Picker *p){
 if(response==GTK_RESPONSE_ACCEPT&&!p->c->busy&&!g_strcmp0(p->directory,p->c->data_dir)){copilot_settings_choose_model(p->c,value(p->model),value(p->effort));}
 gtk_widget_destroy(GTK_WIDGET(d));
}
static void picker_row(GtkListBox *list,GtkListBoxRow *row,Picker *p){
 if(p->presenting||!row){return;}
 gint column=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(list),"column"));GtkWidget *combos[]={p->provider,p->model,p->effort};gtk_combo_box_set_active(GTK_COMBO_BOX(combos[column]),gtk_list_box_row_get_index(row));if(column==2)picker_present(p);
}
static void picker_present(Picker *p){
 if(!p->popover||p->presenting){return;}
 p->presenting=TRUE;GtkWidget *combos[]={p->provider,p->model,p->effort};
 for(gint i=0;i<3;i++){GtkWidget *list=p->columns[i];ui_clear(list);GtkTreeModel *model=gtk_combo_box_get_model(GTK_COMBO_BOX(combos[i]));GtkTreeIter iter;gboolean valid=gtk_tree_model_get_iter_first(model,&iter);gint index=0,active=gtk_combo_box_get_active(GTK_COMBO_BOX(combos[i]));while(valid){gchar *text=NULL;gtk_tree_model_get(model,&iter,0,&text,-1);GtkWidget *label=ui_label(text?text:"");gtk_widget_set_margin_start(label,12);gtk_widget_set_margin_end(label,12);gtk_widget_set_margin_top(label,8);gtk_widget_set_margin_bottom(label,8);gtk_container_add(GTK_CONTAINER(list),label);g_free(text);if(index==active)gtk_list_box_select_row(GTK_LIST_BOX(list),gtk_list_box_get_row_at_index(GTK_LIST_BOX(list),index));index++;valid=gtk_tree_model_iter_next(model,&iter);}gtk_widget_set_sensitive(list,gtk_widget_get_sensitive(combos[i]));gtk_widget_show_all(list);}
 p->presenting=FALSE;
}
static void picker_closed(GtkPopover *popover,Picker *p){(void)popover;gtk_dialog_response(GTK_DIALOG(p->dialog),GTK_RESPONSE_CANCEL);}
static void picker_apply(GtkButton *button,Picker *p){(void)button;if(!*value(p->model))return;gtk_dialog_response(GTK_DIALOG(p->dialog),GTK_RESPONSE_ACCEPT);}
void copilot_model_picker_open(GtkButton *b,LinuxClient *c){
 (void)b;if(c->busy){return;}
 J *r=ui_call(c,UI_WORKSPACE,ui_op("config.list"));if(!r)return;
 Picker *p=g_new0(Picker,1);p->c=c;p->registry=r;p->directory=g_strdup(c->data_dir);p->groups=json_object_new_array();p->dialog=gtk_dialog_new_with_buttons("选择聊天模型",c->window,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"取消",GTK_RESPONSE_CANCEL,"使用模型",GTK_RESPONSE_ACCEPT,NULL);gtk_window_set_default_size(GTK_WINDOW(p->dialog),720,180);
 GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(p->dialog)),*grid=gtk_grid_new();gtk_container_set_border_width(GTK_CONTAINER(area),20);gtk_grid_set_column_spacing(GTK_GRID(grid),18);gtk_grid_set_row_spacing(GTK_GRID(grid),12);gtk_box_pack_start(GTK_BOX(area),grid,FALSE,FALSE,0);
 GtkWidget **combos[]={&p->provider,&p->model,&p->effort};const char *titles[]={"服务商","模型","思考强度"};for(int i=0;i<3;i++){gtk_grid_attach(GTK_GRID(grid),ui_label(titles[i]),i,0,1,1);*combos[i]=gtk_combo_box_text_new();gtk_widget_set_hexpand(*combos[i],TRUE);atk_object_set_name(gtk_widget_get_accessible(*combos[i]),titles[i]);gtk_grid_attach(GTK_GRID(grid),*combos[i],i,1,1,1);}
 J *models=ui_get(r,"models");char *selected_group=NULL;for(size_t i=0;i<count(models);i++){
 J *m=json_object_array_get_idx(models,i);if(!visible(m))continue;char *key=group_key(m);if(!find(p->groups,key)){J *g=json_object_new_object();ui_string(g,"id",key);json_object_array_add(p->groups,g);J *provider=find(ui_get(r,"providers"),ui_text(m,"providerID"));gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->provider),key,provider?ui_text(provider,"name"):ui_text(m,"endpoint"));}if(!g_strcmp0(ui_text(m,"id"),c->model_id)){g_free(selected_group);selected_group=g_strdup(key);}g_free(key);}
 g_signal_connect(p->provider,"changed",G_CALLBACK(provider_changed),p);g_signal_connect(p->model,"changed",G_CALLBACK(model_changed),p);g_signal_connect(p->dialog,"response",G_CALLBACK(picker_response),p);g_signal_connect(p->dialog,"destroy",G_CALLBACK(picker_destroyed),p);
 if(!selected_group||!gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->provider),selected_group)){gtk_combo_box_set_active(GTK_COMBO_BOX(p->provider),0);}
 g_free(selected_group);provider_changed(NULL,p);
 if(b){
  p->popover=gtk_popover_new(GTK_WIDGET(b));GtkWidget *content=gtk_box_new(GTK_ORIENTATION_VERTICAL,12),*columns=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,0);gtk_container_set_border_width(GTK_CONTAINER(content),14);gtk_container_add(GTK_CONTAINER(p->popover),content);gtk_box_pack_start(GTK_BOX(content),columns,TRUE,TRUE,0);
  for(gint i=0;i<3;i++){if(i)gtk_box_pack_start(GTK_BOX(columns),gtk_separator_new(GTK_ORIENTATION_VERTICAL),FALSE,FALSE,8);GtkWidget *column=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);gtk_widget_set_size_request(column,i==1?220:160,220);gtk_box_pack_start(GTK_BOX(column),ui_label(titles[i]),FALSE,FALSE,0);GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);p->columns[i]=gtk_list_box_new();atk_object_set_name(gtk_widget_get_accessible(p->columns[i]),titles[i]);g_object_set_data(G_OBJECT(p->columns[i]),"column",GINT_TO_POINTER(i));gtk_container_add(GTK_CONTAINER(scroll),p->columns[i]);gtk_box_pack_start(GTK_BOX(column),scroll,TRUE,TRUE,0);gtk_box_pack_start(GTK_BOX(columns),column,TRUE,TRUE,0);g_signal_connect(p->columns[i],"row-selected",G_CALLBACK(picker_row),p);}
  GtkWidget *actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);gtk_box_pack_start(GTK_BOX(content),actions,FALSE,FALSE,0);ui_button(actions,"使用模型",G_CALLBACK(picker_apply),p);g_signal_connect(p->popover,"closed",G_CALLBACK(picker_closed),p);picker_present(p);gtk_widget_show_all(p->popover);gtk_popover_popup(GTK_POPOVER(p->popover));
 }else gtk_widget_show_all(p->dialog);
}
