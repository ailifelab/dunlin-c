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
void copilot_settings_pager_init(CopilotSettingsPager *pager,GtkWidget *box,GCallback turn,gpointer data)
{
    pager->bar=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    gtk_box_pack_start(GTK_BOX(box),pager->bar,FALSE,FALSE,0);
    pager->back=ui_button(pager->bar,"上一页",turn,data);
    pager->status=ui_label("");
    gtk_label_set_xalign(GTK_LABEL(pager->status),0.5f);
    gtk_box_pack_start(GTK_BOX(pager->bar),pager->status,TRUE,TRUE,0);
    pager->next=ui_button(pager->bar,"下一页",turn,data);
    gtk_widget_show_all(pager->bar);
    gtk_widget_set_no_show_all(pager->bar,TRUE);
    gtk_widget_hide(pager->bar);
}

void copilot_settings_pager_update(CopilotSettingsPager *pager,guint total,const char *unit)
{
    guint pages=total?1+(total-1)/COPILOT_SETTINGS_PAGE_SIZE:1;
    pager->index=MIN(pager->index,pages-1);
    if(!pager->bar)return;
    gchar *text=g_strdup_printf("第 %u / %u 页 · 共 %u 个%s",pager->index+1,pages,total,unit);
    gtk_label_set_text(GTK_LABEL(pager->status),text);
    g_free(text);
    gtk_widget_set_sensitive(pager->back,pager->index>0);
    gtk_widget_set_sensitive(pager->next,pager->index+1<pages);
    gtk_widget_set_visible(pager->bar,pages>1);
}

typedef struct {
    LinuxClient *c;
    gint refs,stopped;
    gboolean closed,working;
    char *directory,*verify_model;
    J *base,*provider,*inventory;
    GtkWidget *dialog,*rows,*notice,*save,*refresh,*search,*scroll,*discard;
    GtkComboBox *group;
    CopilotSettingsPager pager;
    /* 新条目用服务端 ID。已保存配置用本地 ID，同一模型可有多套参数。 */
    GHashTable *selected,*batch_ids;
    GCallback edit;
    gpointer edit_data;
} Inventory;

static void retain(Inventory *u){g_atomic_int_inc(&u->refs);}
static void release(Inventory *u)
{
    if(!g_atomic_int_dec_and_test(&u->refs))return;
    json_object_put(u->base);
    json_object_put(u->provider);
    json_object_put(u->inventory);
    g_hash_table_destroy(u->selected);
    if(u->batch_ids)g_hash_table_unref(u->batch_ids);
    g_free(u->directory);
    g_free(u->verify_model);
    g_free(u);
}

static void selection(GtkToggleButton *button,Inventory *u)
{
    const char *profile=g_object_get_data(G_OBJECT(button),"profile-id");
    const char *id=profile?profile:g_object_get_data(G_OBJECT(button),"model-id");
    GHashTable *selected=profile?u->batch_ids:u->selected;
    if(gtk_toggle_button_get_active(button))g_hash_table_add(selected,g_strdup(id));
    else {
        g_hash_table_remove(selected,id);
        if(g_object_get_data(G_OBJECT(button),"incompatible"))gtk_widget_set_sensitive(GTK_WIDGET(button),FALSE);
    }
}

static GtkWidget *choice_row(Inventory *u,J *item,J *remote)
{
    const char *profile=*ui_text(item,"model")?ui_text(item,"id"):NULL;
    const char *id=profile?ui_text(item,"model"):ui_text(item,"id");
    const char *name=ui_text(item,"name");
    gboolean compatible=!ui_get(remote,"compatible")||json_object_get_boolean(ui_get(remote,"compatible"));
    gboolean checked=profile?g_hash_table_contains(u->batch_ids,profile):g_hash_table_contains(u->selected,id);
    GtkWidget *row=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);
    gtk_widget_set_hexpand(row,TRUE);
    GtkWidget *choice=gtk_check_button_new_with_label(*name?name:id);
    GtkWidget *caption=gtk_bin_get_child(GTK_BIN(choice));
    gtk_label_set_ellipsize(GTK_LABEL(caption),PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(caption),48);
    g_autofree gchar *identity=*name&&strcmp(name,id)?g_strdup_printf("%s\n%s",name,id):g_strdup(id);
    gtk_widget_set_tooltip_text(choice,compatible?identity:"当前客户端尚不兼容此模型，已有选择可取消。");
    gtk_widget_set_sensitive(choice,compatible||checked);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(choice),checked);
    g_object_set_data_full(G_OBJECT(choice),"model-id",g_strdup(id),g_free);
    if(profile)g_object_set_data_full(G_OBJECT(choice),"profile-id",g_strdup(profile),g_free);
    if(!compatible)g_object_set_data(G_OBJECT(choice),"incompatible",GINT_TO_POINTER(1));
    g_signal_connect(choice,"toggled",G_CALLBACK(selection),u);
    gtk_box_pack_start(GTK_BOX(row),choice,TRUE,TRUE,0);
    g_object_set_data(G_OBJECT(row),"model-choice",choice);
    if(profile&&u->edit){
        GtkWidget *edit=ui_button(row,"参数…",u->edit,u->edit_data);
        g_object_set_data_full(G_OBJECT(edit),"row-id",g_strdup(profile),g_free);
        gchar *tip=g_strdup_printf("编辑「%s」的模型 ID、最大输出和上下文预算。",name);
        gtk_widget_set_tooltip_text(edit,tip);
        g_free(tip);
    }
    return row;
}

static gboolean matches(const char *needle,const char *name,const char *id)
{
    if(!*needle)return TRUE;
    gchar *folded=g_utf8_casefold(name,-1);
    gboolean found=strstr(folded,needle)!=NULL;
    g_free(folded);
    if(found)return TRUE;
    folded=g_utf8_casefold(id,-1);
    found=strstr(folded,needle)!=NULL;
    g_free(folded);
    return found;
}

static void show_missing(Inventory *u,GHashTable *remote)
{
    if(!u->discard)return;
    GHashTableIter it;
    gpointer id;
    GString *tip=g_string_new("仅移除目录中已不存在的未保存选择");
    guint count=0;
    g_hash_table_iter_init(&it,u->selected);
    while(g_hash_table_iter_next(&it,&id,NULL)){
        if(g_hash_table_contains(remote,id))continue;
        if(count<6)g_string_append_printf(tip,"\n%s",(const char *)id);
        count++;
    }
    if(count>6)g_string_append_printf(tip,"\n另有 %u 项",count-6);
    gtk_widget_set_tooltip_text(u->discard,tip->str);
    g_string_free(tip,TRUE);
    gtk_widget_set_visible(u->discard,count>0);
}

static void render(Inventory *u)
{
    ui_clear(u->rows);
    GHashTable *known=g_hash_table_new(g_str_hash,g_str_equal);
    GHashTable *remote=g_hash_table_new(g_str_hash,g_str_equal);
    GPtrArray *results=g_ptr_array_new();
    gchar *needle=g_utf8_casefold(u->search?gtk_entry_get_text(GTK_ENTRY(u->search)):"",-1);
    J *models=ui_get(u->base,"models");
    for(size_t i=0;i<count(models);i++){
        J *m=json_object_array_get_idx(models,i);
        if(g_strcmp0(ui_text(m,"providerID"),ui_text(u->provider,"id")))continue;
        const char *id=ui_text(m,"model");
        g_hash_table_add(known,(gpointer)id);
        if(matches(needle,ui_text(m,"name"),id))g_ptr_array_add(results,m);
    }
    for(size_t i=0;i<count(u->inventory);i++){
        J *m=json_object_array_get_idx(u->inventory,i);
        const char *id=ui_text(m,"id");
        if(!*id||g_hash_table_contains(remote,id))continue;
        g_hash_table_insert(remote,(gpointer)id,m);
        if(!g_hash_table_contains(known,id)&&matches(needle,ui_text(m,"name"),id))g_ptr_array_add(results,m);
    }
    show_missing(u,remote);
    copilot_settings_pager_update(&u->pager,results->len,"模型");
    guint start=u->pager.index*COPILOT_SETTINGS_PAGE_SIZE;
    for(guint i=start;i<MIN(results->len,start+COPILOT_SETTINGS_PAGE_SIZE);i++){
        J *item=g_ptr_array_index(results,i);
        const char *wire=ui_text(item,"model");
        GtkWidget *row=choice_row(u,item,*wire?g_hash_table_lookup(remote,wire):item);
        if(GTK_IS_GRID(u->rows)){
            guint position=i-start;
            gtk_grid_attach(GTK_GRID(u->rows),row,position%2,position/2,1,1);
        }else gtk_box_pack_start(GTK_BOX(u->rows),row,FALSE,FALSE,3);
    }
    if(!results->len){
        GtkWidget *empty=ui_label(*needle?"没有匹配的模型。请换个名称或 ID。":"暂无模型。请刷新列表或手动添加。");
        if(GTK_IS_GRID(u->rows))gtk_grid_attach(GTK_GRID(u->rows),empty,0,0,2,1);
        else gtk_box_pack_start(GTK_BOX(u->rows),empty,FALSE,FALSE,0);
    }
    g_free(needle);
    g_ptr_array_unref(results);
    g_hash_table_destroy(remote);
    g_hash_table_destroy(known);
    gtk_widget_show_all(u->rows);
    if(u->scroll)gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(u->scroll)),0);
}

static void discard_missing(GtkButton *button,Inventory *u)
{
    (void)button;
    if(u->closed||u->working||u->c->busy||u->c->closing||u->c->pending_identity||
       !u->inventory||g_strcmp0(u->directory,u->c->data_dir))return;
    /* 刷新本身不丢弃草稿，只有用户明确选择时才按最后一次有效目录移除缺失项。 */
    GHashTable *available=g_hash_table_new(g_str_hash,g_str_equal);
    for(size_t i=0;i<count(u->inventory);i++){
        J *row=json_object_array_get_idx(u->inventory,i);
        g_hash_table_add(available,(gpointer)ui_text(row,"id"));
    }
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it,u->selected);
    while(g_hash_table_iter_next(&it,&id,NULL))
        if(!g_hash_table_contains(available,id))g_hash_table_iter_remove(&it);
    g_hash_table_destroy(available);
    render(u);
    gtk_label_set_text(GTK_LABEL(u->notice),"已移除失效选择，其他勾选保留。请核对后保存选择。");
}

static void filter_choices(GtkEditable *entry,Inventory *u)
{
    (void)entry;
    u->pager.index=0;
    render(u);
}

static void turn_inventory(GtkButton *button,Inventory *u)
{
    if(GTK_WIDGET(button)==u->pager.next)u->pager.index++;
    else if(u->pager.index)u->pager.index--;
    render(u);
}

static int cancelled(void *p){return g_atomic_int_get(&((Inventory*)p)->stopped);}
typedef struct {Inventory *ui;char *result;gboolean missing_credential;} Loaded;

static const char *load_failure(J *reply,gboolean missing_credential)
{
    const char *error=ui_text(reply,"error");
    int status=json_object_get_int(ui_get(reply,"httpStatus"));
    if(missing_credential)return "无法读取当前凭据。请检查系统钥匙串是否已解锁，原配置和选择已保留。";
    if(!strcmp(error,"account_models_timeout"))return "读取 DeepSeek 账号模型列表超时，原选择保留。请检查网络后刷新。";
    if(!strcmp(error,"model_inventory_timeout"))return "读取模型列表超时。请检查网络后刷新，原配置和选择已保留。";
    if(status==401)return "服务商拒绝了认证。请检查认证方式或密钥，原配置和选择已保留。";
    if(status==403)return "当前账号无权读取模型目录。原配置和选择已保留，也可手动添加模型。";
    if(status==429)return "服务商暂时限流。请稍后刷新，原配置和选择已保留。";
    if(status>=500)return "服务商暂时不可用。请稍后刷新，原配置和选择已保留。";
    return "无法读取模型列表，原选择保留。请重试或手动添加模型。";
}

static gboolean loaded(gpointer raw)
{
    Loaded *r=raw;
    Inventory *u=r->ui;
    if(!u->closed&&!u->c->closing&&!u->c->pending_identity&&!g_strcmp0(u->directory,u->c->data_dir)){
        J *reply=r->result?json_tokener_parse(r->result):NULL;
        if(json_object_get_boolean(ui_get(reply,"ok"))&&json_object_is_type(ui_get(reply,"models"),json_type_array)){
            json_object_put(u->inventory);
            u->inventory=json_object_get(ui_get(reply,"models"));
            render(u);
            if(u->verify_model){
                gtk_label_set_text(GTK_LABEL(u->notice),find(u->inventory,u->verify_model)?
                    "已连接服务商，目录中已找到该模型。":"已连接服务商，目录未列出该模型。已保留配置，请核对模型 ID。");
            }else if(count(u->inventory)){
                gchar *text=g_strdup_printf("已连接服务商，读取到 %zu 个模型。",count(u->inventory));
                gtk_label_set_text(GTK_LABEL(u->notice),text);
                g_free(text);
            }else gtk_label_set_text(GTK_LABEL(u->notice),"已连接服务商，目录为空。可手动添加模型。");
        }else gtk_label_set_text(GTK_LABEL(u->notice),load_failure(reply,r->missing_credential));
        json_object_put(reply);
    }else if(!u->closed&&!u->c->closing){
        /* 身份切换也可能取消，不展示之前的目录，也不把仍存活的页面永久锁住。 */
        gtk_label_set_text(GTK_LABEL(u->notice),"身份正在切换，已停止读取。请稍后刷新。");
    }
    if(!u->closed&&!u->c->closing){
        g_clear_pointer(&u->verify_model,g_free);
        u->working=FALSE;
        gtk_widget_set_sensitive(u->save,TRUE);
        gtk_widget_set_sensitive(u->refresh,TRUE);
        if(u->discard)gtk_widget_set_sensitive(u->discard,TRUE);
    }
    dc_free(r->result);
    release(u);
    g_free(r);
    return G_SOURCE_REMOVE;
}

static gpointer load_worker(gpointer raw)
{
    Inventory *u=raw;
    LinuxClient isolated={.data_dir=u->directory};
    const char *auth=ui_text(u->provider,"authentication");
    dc_hooks hooks={.user=u,.cancelled=cancelled};
    Loaded *r=g_new0(Loaded,1);
    r->ui=u;
    if(!cancelled(u)&&(!strcmp(auth,"deepseek-account")||!strcmp(auth,"kimi-account")||!strcmp(auth,"chatgpt-account"))){
        r->result=copilot_account_models(u->directory,auth,ui_text(u->provider,"credentialID"));
    }else if(!cancelled(u)){
        char *secret=copilot_provider_credential(&isolated,u->provider);
        J *cfg=json_object_new_object();
        ui_string(cfg,"base_url",ui_text(u->provider,"endpoint"));
        ui_string(cfg,"protocol",ui_text(u->provider,"protocolName"));
        ui_string(cfg,"desktop_auth",*auth?auth:"auto");
        if(secret){
            if(!cancelled(u))r->result=dc_list_models(json_object_to_json_string_ext(cfg,JSON_C_TO_STRING_PLAIN),secret,&hooks);
            for(volatile char *p=secret;*p;p++)*p=0;
            g_free(secret);
        }else r->missing_credential=TRUE;
        json_object_put(cfg);
    }
    g_idle_add(loaded,r);
    return NULL;
}

static void refresh(GtkButton *button,Inventory *u)
{
    (void)button;
    if(u->working||u->closed||u->c->busy||u->c->closing||u->c->pending_identity||
       g_strcmp0(u->directory,u->c->data_dir))return;
    u->working=TRUE;
    gtk_widget_set_sensitive(u->save,FALSE);
    gtk_widget_set_sensitive(u->refresh,FALSE);
    if(u->discard)gtk_widget_set_sensitive(u->discard,FALSE);
    gtk_label_set_text(GTK_LABEL(u->notice),"正在读取模型列表…");
    retain(u);
    GThread *worker=g_thread_try_new("provider-models",load_worker,u,NULL);
    if(worker)g_thread_unref(worker);
    else{
        u->working=FALSE;
        gtk_widget_set_sensitive(u->save,TRUE);
        gtk_widget_set_sensitive(u->refresh,TRUE);
        if(u->discard)gtk_widget_set_sensitive(u->discard,TRUE);
        gtk_label_set_text(GTK_LABEL(u->notice),"暂时无法开始读取目录，原配置和选择已保留。请稍后重试。");
        release(u);
    }
}
static void link_provider(J *m,J *p){const char *keys[]={"endpoint","protocolName","authentication","credentialID","credentialRevision",NULL};for(int i=0;keys[i];i++)field(m,keys[i],p);ui_string(m,"providerID",ui_text(p,"id"));}
static void saved_choices(Inventory *u,const char *focus_id)
{
    g_hash_table_remove_all(u->selected);
    g_hash_table_remove_all(u->batch_ids);
    J *models=ui_get(u->base,"models");
    guint index=0;
    for(size_t i=0;i<count(models);i++){
        J *m=json_object_array_get_idx(models,i);
        if(g_strcmp0(ui_text(m,"providerID"),ui_text(u->provider,"id")))continue;
        if(visible(m))g_hash_table_add(u->batch_ids,g_strdup(ui_text(m,"id")));
        if(focus_id&&!g_strcmp0(ui_text(m,"id"),focus_id))u->pager.index=index/COPILOT_SETTINGS_PAGE_SIZE;
        index++;
    }
}

static void apply_choice(J *model,J *choice)
{
    if(ui_get(choice,"inputModalities"))field(model,"inputModalities",choice);
    if(ui_get(choice,"thinkingToggleSupported"))field(model,"thinkingToggleSupported",choice);
    if(!ui_get(choice,"reasoningCapabilities"))return;
    field(model,"reasoningCapabilities",choice);
    const char *effort=ui_text(model,"reasoningEffort");
    gboolean supported=!strcmp(effort,"default")||!*effort;
    J *caps=ui_get(choice,"reasoningCapabilities");
    for(size_t c=0;c<count(caps);c++){
        const char *v=json_object_get_string(json_object_array_get_idx(caps,c));
        if(!g_strcmp0(v,effort)||(!g_strcmp0(v,"levels")&&
           (!strcmp(effort,"low")||!strcmp(effort,"medium")||!strcmp(effort,"high"))))supported=TRUE;
    }
    if(!supported)json_object_object_del(model,"reasoningEffort");
}

static void save(GtkButton *b,Inventory *u)
{
    (void)b;
    if(u->working||u->closed||u->c->busy||u->c->closing||u->c->pending_identity||
       g_strcmp0(u->directory,u->c->data_dir))return;
    /* 在嵌入列表上再次核对当前服务商，防止异步更新期间误保存其他分组。 */
    if(u->group&&g_strcmp0(gtk_combo_box_get_active_id(u->group),ui_text(u->provider,"id"))){
        gtk_label_set_text(GTK_LABEL(u->notice),"服务商已变化，未保存。请重新选择服务商后再试。");
        return;
    }
    J *models=copy(ui_get(u->base,"models"));
    J *providers=copy(ui_get(u->base,"providers"));
    J *provider=find(providers,ui_text(u->provider,"id"));
    GHashTable *remote=g_hash_table_new(g_str_hash,g_str_equal);
    for(size_t i=0;i<count(u->inventory);i++){
        J *choice=json_object_array_get_idx(u->inventory,i);
        g_hash_table_insert(remote,(gpointer)ui_text(choice,"id"),choice);
    }
    for(size_t i=0;i<count(models);i++){
        J *m=json_object_array_get_idx(models,i);
        if(g_strcmp0(ui_text(m,"providerID"),ui_text(u->provider,"id")))continue;
        const char *id=ui_text(m,"model");
        gboolean enabled=g_hash_table_contains(u->batch_ids,ui_text(m,"id"));
        /* 原列表保存时明确记录本组可见性。目录参数只初始化新条目，不能覆盖已有配置。 */
        json_object_object_add(m,"chatVisible",json_object_new_boolean(enabled));
        if(enabled){
            J *choice=g_hash_table_lookup(remote,id);
            if(choice&&provider&&!*ui_text(provider,"testModel"))ui_string(provider,"testModel",id);
        }
    }
    g_hash_table_destroy(remote);
    guint added=0;
    for(size_t i=0;i<count(u->inventory);i++){
        J *choice=json_object_array_get_idx(u->inventory,i);
        const char *id=ui_text(choice,"id");
        if(!g_hash_table_contains(u->selected,id))continue;
        if(ui_get(choice,"compatible")&&!json_object_get_boolean(ui_get(choice,"compatible")))continue;
        J *m=json_object_new_object();
        char *uuid=g_uuid_string_random();
        ui_string(m,"id",uuid);
        g_free(uuid);
        ui_string(m,"name",*ui_text(choice,"name")?ui_text(choice,"name"):id);
        ui_string(m,"model",id);
        link_provider(m,u->provider);
        json_object_object_add(m,"chatVisible",json_object_new_boolean(1));
        gint64 output=json_object_get_int64(ui_get(choice,"outputLimit"));
        gint64 window=json_object_get_int64(ui_get(choice,"contextLimit"));
        gint64 maximum=output>0?MIN(4096,output):4096;
        /* 预留 512 和至少一个输入位置，避免目录中较小窗口一保存就超界。 */
        if(window>0){
            field(m,"contextLimit",choice);
            maximum=MIN(maximum,MAX(1,window-513));
        }
        field(m,"inputLimit",choice);
        field(m,"outputLimit",choice);
        apply_choice(m,choice);
        /* 目录返回的限额只是一份声明。换账号时需要与手填上限和已绑定的核验记录区分。 */
        const char *auth=ui_text(u->provider,"authentication");
        if((!strcmp(auth,"deepseek-account")||!strcmp(auth,"kimi-account")||!strcmp(auth,"chatgpt-account"))&&
           (window>0||output>0||ui_get(choice,"inputLimit")||ui_get(choice,"inputModalities")))
            ui_string(m,"contextSource","服务模型目录声明");
        json_object_object_add(m,"maxOutput",json_object_new_int64(maximum));
        json_object_array_add(models,m);
        if(provider&&!*ui_text(provider,"testModel"))ui_string(provider,"testModel",id);
        added++;
    }
    if(added!=g_hash_table_size(u->selected)){
        json_object_put(models);
        json_object_put(providers);
        gtk_label_set_text(GTK_LABEL(u->notice),"服务商目录已变化，部分已选模型不可用。请刷新、取消勾选或移除失效选择。");
        return;
    }
    J *q=ui_op("config.save");
    field(q,"revision",u->base);
    json_object_object_add(q,"providers",providers);
    json_object_object_add(q,"models",models);
    J *result=ui_call(u->c,UI_WORKSPACE,q);
    if(!result){
        gtk_label_set_text(GTK_LABEL(u->notice),"保存失败。配置可能已变化或正在使用，请关闭后重新打开。");
        return;
    }
    if(u->dialog){
        json_object_put(u->base);
        u->base=json_object_get(result);
        saved_choices(u,NULL);
        render(u);
        gtk_label_set_text(GTK_LABEL(u->notice),"已保存。取消勾选只隐藏快捷入口，已有聊天保留。");
    }else g_object_set_data(G_OBJECT(u->c->window),"presentation.inventory.saved",GINT_TO_POINTER(1));
    json_object_put(result);
    /* 刷新会销毁嵌入视图，之后不能再访问 u。 */
    copilot_settings_refresh(u->c);
}

static void destroyed(GtkWidget *w,Inventory *u){(void)w;u->closed=TRUE;g_atomic_int_set(&u->stopped,1);release(u);}
static void responded(GtkDialog *d,gint response,gpointer unused){(void)response;(void)unused;gtk_widget_destroy(GTK_WIDGET(d));}

static Inventory *inventory_new(LinuxClient *c,J *base,J *provider,GHashTable *batch_ids,const char *focus)
{
    Inventory *u=g_new0(Inventory,1);
    u->c=c;
    u->refs=1;
    u->directory=g_strdup(c->data_dir);
    u->base=json_object_get(base);
    u->provider=copy(provider);
    u->selected=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
    u->batch_ids=batch_ids?g_hash_table_ref(batch_ids):g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
    saved_choices(u,focus);
    return u;
}

static void inventory_controls(Inventory *u,GtkWidget *box)
{
    u->search=gtk_search_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(u->search),"搜索模型名称或 ID");
    atk_object_set_name(gtk_widget_get_accessible(u->search),"搜索模型");
    gtk_widget_set_tooltip_text(u->search,"按名称或服务端 ID 搜索全部页，筛选不会改变勾选。");
    gtk_box_pack_start(GTK_BOX(box),u->search,FALSE,FALSE,0);
    copilot_settings_pager_init(&u->pager,box,G_CALLBACK(turn_inventory),u);
    if(u->dialog){
        u->scroll=gtk_scrolled_window_new(NULL,NULL);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(u->scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(u->scroll),100);
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(u->scroll),300);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(u->scroll),TRUE);
        gtk_scrolled_window_set_overlay_scrolling(GTK_SCROLLED_WINDOW(u->scroll),FALSE);
        u->rows=gtk_box_new(GTK_ORIENTATION_VERTICAL,6);
        gtk_container_add(GTK_CONTAINER(u->scroll),u->rows);
        gtk_box_pack_start(GTK_BOX(box),u->scroll,TRUE,TRUE,0);
    }else{
        /* 设置页已有外层滚动。当前页按行排成两列，翻页和勾选仍按原始顺序处理。 */
        u->rows=gtk_grid_new();
        gtk_grid_set_column_homogeneous(GTK_GRID(u->rows),TRUE);
        gtk_grid_set_column_spacing(GTK_GRID(u->rows),16);
        gtk_grid_set_row_spacing(GTK_GRID(u->rows),6);
        gtk_box_pack_start(GTK_BOX(box),u->rows,FALSE,FALSE,0);
    }
    gboolean saved=!u->dialog&&g_object_get_data(G_OBJECT(u->c->window),"presentation.inventory.saved");
    u->notice=ui_label(saved?"已保存。取消勾选只隐藏快捷入口，已有聊天保留。":
                       "勾选要在聊天中显示的模型。取消勾选会隐藏快捷入口，已有聊天保留。");
    if(saved)g_object_set_data(G_OBJECT(u->c->window),"presentation.inventory.saved",NULL);
    gtk_box_pack_start(GTK_BOX(box),u->notice,FALSE,FALSE,0);
    GtkWidget *actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
    gtk_box_pack_start(GTK_BOX(box),actions,FALSE,FALSE,0);
    u->refresh=ui_button(actions,"刷新模型列表",G_CALLBACK(refresh),u);
    u->save=ui_button(actions,"保存选择",G_CALLBACK(save),u);
    u->discard=ui_button(actions,"移除失效选择",G_CALLBACK(discard_missing),u);
    gtk_widget_set_no_show_all(u->discard,TRUE);
    gtk_widget_set_tooltip_text(u->refresh,"读取服务商目录，不发送聊天内容。目录可用不代表模型一定能生成回复。");
    gtk_widget_set_tooltip_text(u->save,"保存所有页的选择。取消勾选只隐藏快捷入口，已有聊天保留。");
    g_signal_connect(u->search,"changed",G_CALLBACK(filter_choices),u);
    g_signal_connect(u->dialog?u->dialog:box,"destroy",G_CALLBACK(destroyed),u);
    render(u);
}

void copilot_provider_models_open_from(LinuxClient *c,const char *id,GtkWidget *source)
{
    if(c->busy||c->closing||c->pending_identity)return;
    J *base=ui_call(c,UI_WORKSPACE,ui_op("config.list"));
    J *provider=find(ui_get(base,"providers"),id);
    if(!provider){json_object_put(base);return;}
    Inventory *u=inventory_new(c,base,provider,NULL,NULL);
    json_object_put(base);
    u->dialog=gtk_dialog_new_with_buttons("选择聊天模型",ui_window_owner(source,c->window),
        GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"关闭",GTK_RESPONSE_CLOSE,NULL);
    gtk_window_set_default_size(GTK_WINDOW(u->dialog),620,460);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(u->dialog));
    gtk_container_set_border_width(GTK_CONTAINER(area),20);
    gtk_box_set_spacing(GTK_BOX(area),12);
    gtk_box_pack_start(GTK_BOX(area),ui_label(ui_text(u->provider,"name")),FALSE,FALSE,0);
    inventory_controls(u,area);
    g_signal_connect(u->dialog,"response",G_CALLBACK(responded),NULL);
    gtk_widget_show_all(u->dialog);
    refresh(NULL,u);
}

void copilot_provider_models_open(LinuxClient *c,const char *id){copilot_provider_models_open_from(c,id,NULL);}

GtkWidget *copilot_provider_models_view(LinuxClient *c,J *base,const char *id,GtkComboBox *group,GHashTable *batch_ids,
    GCallback edit,gpointer edit_data,const char *focus_id,gboolean discover)
{
    J *provider=find(ui_get(base,"providers"),id);
    if(!provider)return ui_label("选择服务商后查看模型列表。");
    Inventory *u=inventory_new(c,base,provider,batch_ids,focus_id);
    u->group=group;
    u->edit=edit;
    u->edit_data=edit_data;
    GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);
    const char *auth=ui_text(provider,"authentication"),*protocol=ui_text(provider,"protocolName");
    g_object_set_data(G_OBJECT(box),"provider-inventory",u);
    const char *kind=!strcmp(auth,"deepseek-account")?"DeepSeek / DSH 账号接入 · Messages 兼容格式，非 Anthropic 服务":
        !strcmp(auth,"kimi-account")?"Kimi Code 账号套餐":!strcmp(auth,"chatgpt-account")?"ChatGPT / Codex 账号套餐":
        !strcmp(protocol,"anthropic")?"Messages 兼容接口":!strcmp(protocol,"responses")?"Responses 兼容接口":
        !strcmp(protocol,"gemini")?"Gemini 接口":!strcmp(protocol,"ollama")?"Ollama 接口":"Chat Completions 兼容接口";
    gchar *connection=g_strdup_printf("%s · %s",ui_text(provider,"endpoint"),kind);
    GtkWidget *metadata=ui_label(connection);
    gtk_label_set_line_wrap(GTK_LABEL(metadata),FALSE);
    gtk_label_set_ellipsize(GTK_LABEL(metadata),PANGO_ELLIPSIZE_END);
    gtk_widget_set_tooltip_text(metadata,connection);
    g_free(connection);
    gtk_style_context_add_class(gtk_widget_get_style_context(metadata),"dim-label");
    gtk_box_pack_start(GTK_BOX(box),metadata,FALSE,FALSE,0);
    inventory_controls(u,box);
    /* 仅新增或修改连接后自动读取目录，不在浏览设置或改名时请求凭据。 */
    if(discover){
        J *model=focus_id?find(ui_get(base,"models"),focus_id):NULL;
        if(model)u->verify_model=g_strdup(ui_text(model,"model"));
        refresh(NULL,u);
    }
    return box;
}

gboolean copilot_provider_models_edited(GtkWidget *view,J *registry,const char *provider,
                                       const char *focus_id,gboolean discover)
{
    Inventory *u=view?g_object_get_data(G_OBJECT(view),"provider-inventory"):NULL;
    J *models=ui_get(registry,"models"),*focus=find(models,focus_id);
    if(!u||!focus||u->closed||g_strcmp0(u->directory,u->c->data_dir)||
       g_strcmp0(ui_text(focus,"providerID"),provider)||
       !json_object_equal(u->provider,find(ui_get(registry,"providers"),provider)))return FALSE;
    /* 按本地 ID 记住相对原快照的勾选差异。相同服务端 ID 可能对应多套本地参数。 */
    GHashTable *changes=g_hash_table_new(g_str_hash,g_str_equal);
    J *before=ui_get(u->base,"models");
    for(size_t i=0;i<count(before);i++){
        J *row=json_object_array_get_idx(before,i);
        const char *id=ui_text(row,"id");
        if(g_strcmp0(ui_text(row,"providerID"),provider))continue;
        gboolean checked=g_hash_table_contains(u->batch_ids,id);
        if(visible(row)!=checked)g_hash_table_insert(changes,(gpointer)id,GINT_TO_POINTER(checked?1:2));
    }
    g_hash_table_remove_all(u->batch_ids);
    guint index=0;
    for(size_t i=0;i<count(models);i++){
        J *row=json_object_array_get_idx(models,i);
        if(g_strcmp0(ui_text(row,"providerID"),provider))continue;
        const char *id=ui_text(row,"id");
        int delta=GPOINTER_TO_INT(g_hash_table_lookup(changes,id));
        if(delta?delta==1:visible(row))g_hash_table_add(u->batch_ids,g_strdup(id));
        if(row==focus)u->pager.index=index/COPILOT_SETTINGS_PAGE_SIZE;
        /* 已通过编辑器入库的候选不能在下一次保存时重复添加。 */
        g_hash_table_remove(u->selected,ui_text(row,"model"));
        index++;
    }
    g_hash_table_destroy(changes);
    json_object_put(u->base);
    u->base=json_object_get(registry);
    g_signal_handlers_block_by_func(u->search,filter_choices,u);
    gtk_entry_set_text(GTK_ENTRY(u->search),"");
    g_signal_handlers_unblock_by_func(u->search,filter_choices,u);
    render(u);
    if(discover){
        g_free(u->verify_model);
        u->verify_model=g_strdup(ui_text(focus,"model"));
        refresh(NULL,u);
    }
    return TRUE;
}

typedef struct {
    LinuxClient *c;
    J *registry;
    GHashTable *profiles;
    char *directory,*chat;
    GtkWidget *dialog,*provider,*model,*effort,*popover,*columns[3],*search,*apply;
    CopilotSettingsPager pager;
    guint dismiss;
    gboolean syncing,presenting;
} Picker;
static void picker_present(Picker *,gint first_column);
static const char *value(GtkWidget *combo){const char *s=gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));return s?s:"";}
static char *group_key(J *m){const char *provider=ui_text(m,"providerID");return *provider?g_strconcat("provider:",provider,NULL):g_strconcat("connection:",ui_text(m,"protocolName"),":",ui_text(m,"endpoint"),NULL);}
static gboolean cap(J *m,const char *name){J *a=ui_get(m,"reasoningCapabilities");for(size_t i=0;i<count(a);i++)if(!g_strcmp0(json_object_get_string(json_object_array_get_idx(a,i)),name))return TRUE;return FALSE;}
static void model_changed(GtkComboBox *b,Picker *p){
 if(p->syncing)return;
 J *m=g_hash_table_lookup(p->profiles,value(p->model));
 gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(p->effort));gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->effort),"default","默认");int n=1;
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
 gtk_dialog_set_response_sensitive(GTK_DIALOG(p->dialog),GTK_RESPONSE_ACCEPT,m!=NULL);
 /* 键盘选中行时只更新其右侧列，不销毁仍持有焦点的 GtkListBoxRow。 */
 picker_present(p,b?2:1);
}
static void provider_changed(GtkComboBox *b,Picker *p){
 (void)b;p->syncing=TRUE;
 if(p->search)gtk_entry_set_text(GTK_ENTRY(p->search),"");
 gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(p->model));J *models=ui_get(p->registry,"models");for(size_t i=0;i<count(models);i++){
 J *m=json_object_array_get_idx(models,i);char *key=group_key(m);if(visible(m)&&!strcmp(key,value(p->provider)))gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->model),ui_text(m,"id"),ui_text(m,"name"));g_free(key);}
 if(!gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->model),p->c->model_id?p->c->model_id:"")){gtk_combo_box_set_active(GTK_COMBO_BOX(p->model),0);}
 p->pager.index=MAX(0,gtk_combo_box_get_active(GTK_COMBO_BOX(p->model)))/COPILOT_SETTINGS_PAGE_SIZE;
 p->syncing=FALSE;model_changed(NULL,p);
}
static void picker_destroyed(GtkWidget *w,Picker *p)
{
    (void)w;
    if(p->dismiss)g_source_remove(p->dismiss);
    if(p->popover){
        GtkWidget *popover=p->popover;
        p->popover=NULL;
        g_signal_handlers_disconnect_by_data(popover,p);
        gtk_widget_destroy(popover);
    }
    g_hash_table_unref(p->profiles);
    json_object_put(p->registry);
    g_free(p->directory);
    g_free(p->chat);
    g_free(p);
}

static void picker_response(GtkDialog *dialog,gint response,Picker *p)
{
    LinuxClient *c=p->c;
    gboolean current=!p->dismiss&&!c->busy&&!c->closing&&!c->pending_identity&&!c->transition&&
        !g_strcmp0(p->directory,c->data_dir)&&!g_strcmp0(p->chat,c->chat_id);
    g_autofree gchar *model=g_strdup(value(p->model)),*effort=g_strdup(value(p->effort));
    gint64 revision=json_object_get_int64(ui_get(p->registry,"revision"));
    /* 先释放选择弹层再打开预览，不把选择延迟到可能已换聊天的下一次事件循环。 */
    gtk_widget_destroy(GTK_WIDGET(dialog));
    if(!current)return;
    if(response==GTK_RESPONSE_ACCEPT)copilot_settings_choose_model(c,model,effort,revision);
    else if(response==GTK_RESPONSE_APPLY)copilot_show(c,"model-settings");
}

static void picker_row(GtkListBox *list,GtkListBoxRow *row,Picker *p)
{
    if(p->presenting||!row)return;
    gint column=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(list),"column"));
    GtkWidget *combos[]={p->provider,p->model,p->effort};
    gint index=GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row),"picker-index"));
    gtk_combo_box_set_active(GTK_COMBO_BOX(combos[column]),index);
}

static void picker_present(Picker *p,gint first_column)
{
    if(!p->popover||p->presenting||p->syncing)return;
    p->presenting=TRUE;
    GtkWidget *combos[]={p->provider,p->model,p->effort};
    g_autofree gchar *needle=g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(p->search)),-1);
    gboolean model_shown=first_column==2&&gtk_list_box_get_selected_row(GTK_LIST_BOX(p->columns[1]))!=NULL;
    for(gint i=first_column;i<3;i++){
        GtkWidget *list=p->columns[i];
        ui_clear(list);
        GtkTreeModel *model=gtk_combo_box_get_model(GTK_COMBO_BOX(combos[i]));
        GtkTreeIter iter;
        gint index=0,active=gtk_combo_box_get_active(GTK_COMBO_BOX(combos[i]));
        guint matched=0;
        for(gboolean valid=gtk_tree_model_get_iter_first(model,&iter);valid;
            valid=gtk_tree_model_iter_next(model,&iter),index++){
            g_autofree gchar *text=NULL,*local_id=NULL;
            gtk_tree_model_get(model,&iter,0,&text,1,&local_id,-1);
            const char *wire="";
            if(i==1){
                J *profile=g_hash_table_lookup(p->profiles,local_id);
                wire=ui_text(profile,"model");
                if(!matches(needle,text?text:"",wire))continue;
                if(matched++/COPILOT_SETTINGS_PAGE_SIZE!=p->pager.index)continue;
            }
            GtkWidget *label=ui_label(text?text:"");
            gtk_label_set_ellipsize(GTK_LABEL(label),PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(GTK_LABEL(label),i==1?24:16);
            gtk_widget_set_tooltip_text(label,*wire?wire:text);
            gtk_widget_set_margin_start(label,12);
            gtk_widget_set_margin_end(label,12);
            gtk_widget_set_margin_top(label,8);
            gtk_widget_set_margin_bottom(label,8);
            gtk_container_add(GTK_CONTAINER(list),label);
            GtkWidget *row=gtk_widget_get_parent(label);
            g_object_set_data(G_OBJECT(row),"picker-index",GINT_TO_POINTER(index));
            if(index==active){
                gtk_list_box_select_row(GTK_LIST_BOX(list),GTK_LIST_BOX_ROW(row));
                if(i==1)model_shown=TRUE;
            }
        }
        if(i==1)copilot_settings_pager_update(&p->pager,matched,"模型");
        gtk_widget_set_sensitive(list,gtk_widget_get_sensitive(combos[i])&&(i!=2||model_shown));
        gtk_widget_show_all(list);
    }
    gtk_widget_set_sensitive(p->apply,model_shown);
    p->presenting=FALSE;
}

static void picker_search(GtkEditable *entry,Picker *p)
{
    (void)entry;
    p->pager.index=0;
    picker_present(p,1);
}

static void turn_picker(GtkButton *button,Picker *p)
{
    if(GTK_WIDGET(button)==p->pager.next)p->pager.index++;
    else if(p->pager.index)p->pager.index--;
    picker_present(p,1);
}

static void focus_result(GtkEntry *entry,Picker *p)
{
    (void)entry;
    GtkListBox *list=GTK_LIST_BOX(p->columns[1]);
    GtkListBoxRow *row=gtk_list_box_get_selected_row(list);
    if(!row)row=gtk_list_box_get_row_at_index(list,0);
    if(row)gtk_widget_grab_focus(GTK_WIDGET(row));
}

static void stop_search(GtkSearchEntry *entry,Picker *p)
{
    if(*gtk_entry_get_text(GTK_ENTRY(entry)))gtk_entry_set_text(GTK_ENTRY(entry),"");
    else gtk_popover_popdown(GTK_POPOVER(p->popover));
}

static void picker_settings(GtkButton *button,Picker *p)
{
    (void)button;
    gtk_dialog_response(GTK_DIALOG(p->dialog),GTK_RESPONSE_APPLY);
}

static gboolean dismiss_picker(gpointer data)
{
    Picker *p=data;
    p->dismiss=0;
    gtk_dialog_response(GTK_DIALOG(p->dialog),GTK_RESPONSE_CANCEL);
    return G_SOURCE_REMOVE;
}
static void picker_closed(GtkPopover *popover,Picker *p)
{
    (void)popover;
    /* GTK 在 closed 返回后仍使用浮层恢复焦点。只延迟取消，明确的选用和管理仍同步处理。 */
    if(!p->dismiss)p->dismiss=g_idle_add(dismiss_picker,p);
}
static void picker_popover_destroyed(GtkWidget *popover,Picker *p)
{
    p->popover=NULL;
    picker_closed(GTK_POPOVER(popover),p);
}
static void picker_apply(GtkButton *button,Picker *p){(void)button;if(!*value(p->model))return;gtk_dialog_response(GTK_DIALOG(p->dialog),GTK_RESPONSE_ACCEPT);}
void copilot_model_picker_open(GtkButton *b,LinuxClient *c){
 if(c->busy||c->closing||c->pending_identity||c->transition)return;
 J *r=ui_call(c,UI_WORKSPACE,ui_op("config.list"));if(!r)return;
 J *profiles=ui_get(r,"models");
 gboolean available=FALSE;
 for(size_t i=0;i<count(profiles);i++){
  if(visible(json_object_array_get_idx(profiles,i))){available=TRUE;break;}
 }
 if(!available){
  gboolean configured=count(ui_get(r,"providers"))||count(profiles);
  json_object_put(r);
  copilot_show(c,configured?"model-settings":"provider-settings");
  return;
 }
 Picker *p=g_new0(Picker,1);p->c=c;p->registry=r;p->directory=g_strdup(c->data_dir);p->chat=g_strdup(c->chat_id);
 p->profiles=g_hash_table_new(g_str_hash,g_str_equal);
 p->dialog=gtk_dialog_new_with_buttons("选择聊天模型",c->window,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,"取消",GTK_RESPONSE_CANCEL,"使用模型",GTK_RESPONSE_ACCEPT,NULL);gtk_window_set_default_size(GTK_WINDOW(p->dialog),720,180);
 GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(p->dialog)),*grid=gtk_grid_new();gtk_container_set_border_width(GTK_CONTAINER(area),20);gtk_grid_set_column_spacing(GTK_GRID(grid),18);gtk_grid_set_row_spacing(GTK_GRID(grid),12);gtk_box_pack_start(GTK_BOX(area),grid,FALSE,FALSE,0);
 GtkWidget **combos[]={&p->provider,&p->model,&p->effort};const char *titles[]={"服务商","模型","思考强度"};for(int i=0;i<3;i++){gtk_grid_attach(GTK_GRID(grid),ui_label(titles[i]),i,0,1,1);*combos[i]=gtk_combo_box_text_new();gtk_widget_set_hexpand(*combos[i],TRUE);atk_object_set_name(gtk_widget_get_accessible(*combos[i]),titles[i]);gtk_grid_attach(GTK_GRID(grid),*combos[i],i,1,1,1);}
 GHashTable *groups=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);
 char *selected_group=NULL;
 for(size_t i=0;i<count(profiles);i++){
    J *m=json_object_array_get_idx(profiles,i);
    if(!visible(m))continue;
    /* 索引借用本次选择器持有的注册表，跨页搜索无需逐项重扫整个模型数组。 */
    g_hash_table_insert(p->profiles,(gpointer)ui_text(m,"id"),m);
    g_autofree char *key=group_key(m);
    if(!g_hash_table_contains(groups,key)){
        g_hash_table_add(groups,g_strdup(key));
        J *provider=find(ui_get(r,"providers"),ui_text(m,"providerID"));
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(p->provider),key,provider?ui_text(provider,"name"):ui_text(m,"endpoint"));
    }
    if(!g_strcmp0(ui_text(m,"id"),c->model_id))selected_group=g_strdup(key);
 }
 g_hash_table_unref(groups);
 g_signal_connect(p->provider,"changed",G_CALLBACK(provider_changed),p);g_signal_connect(p->model,"changed",G_CALLBACK(model_changed),p);g_signal_connect(p->dialog,"response",G_CALLBACK(picker_response),p);g_signal_connect(p->dialog,"destroy",G_CALLBACK(picker_destroyed),p);
 if(!selected_group||!gtk_combo_box_set_active_id(GTK_COMBO_BOX(p->provider),selected_group)){gtk_combo_box_set_active(GTK_COMBO_BOX(p->provider),0);}
 g_free(selected_group);provider_changed(NULL,p);
 if(b){
  p->popover=gtk_popover_new(GTK_WIDGET(b));GtkWidget *content=gtk_box_new(GTK_ORIENTATION_VERTICAL,12),*columns=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,0);gtk_container_set_border_width(GTK_CONTAINER(content),14);gtk_container_add(GTK_CONTAINER(p->popover),content);
  p->search=gtk_search_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(p->search),"在当前服务商中搜索模型名称或 ID");
  atk_object_set_name(gtk_widget_get_accessible(p->search),"查找聊天模型");
  gtk_box_pack_start(GTK_BOX(content),p->search,FALSE,FALSE,0);
  g_signal_connect(p->search,"changed",G_CALLBACK(picker_search),p);
  g_signal_connect(p->search,"activate",G_CALLBACK(focus_result),p);
  g_signal_connect(p->search,"stop-search",G_CALLBACK(stop_search),p);
  copilot_settings_pager_init(&p->pager,content,G_CALLBACK(turn_picker),p);
  gtk_box_pack_start(GTK_BOX(content),columns,TRUE,TRUE,0);
  for(gint i=0;i<3;i++){if(i)gtk_box_pack_start(GTK_BOX(columns),gtk_separator_new(GTK_ORIENTATION_VERTICAL),FALSE,FALSE,8);GtkWidget *column=gtk_box_new(GTK_ORIENTATION_VERTICAL,8);gtk_widget_set_size_request(column,i==1?220:160,220);gtk_box_pack_start(GTK_BOX(column),ui_label(titles[i]),FALSE,FALSE,0);GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),GTK_POLICY_NEVER,GTK_POLICY_AUTOMATIC);p->columns[i]=gtk_list_box_new();atk_object_set_name(gtk_widget_get_accessible(p->columns[i]),titles[i]);g_object_set_data(G_OBJECT(p->columns[i]),"column",GINT_TO_POINTER(i));gtk_container_add(GTK_CONTAINER(scroll),p->columns[i]);gtk_box_pack_start(GTK_BOX(column),scroll,TRUE,TRUE,0);gtk_box_pack_start(GTK_BOX(columns),column,TRUE,TRUE,0);g_signal_connect(p->columns[i],"row-selected",G_CALLBACK(picker_row),p);}
  gtk_list_box_set_placeholder(GTK_LIST_BOX(p->columns[1]),ui_label("未找到匹配的模型。"));
  GtkWidget *actions=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,8);
  gtk_box_pack_start(GTK_BOX(content),actions,FALSE,FALSE,0);
  p->apply=ui_button(actions,"使用模型",G_CALLBACK(picker_apply),p);
  ui_button(actions,"管理模型…",G_CALLBACK(picker_settings),p);
  g_signal_connect(p->popover,"closed",G_CALLBACK(picker_closed),p);
  g_signal_connect(p->popover,"destroy",G_CALLBACK(picker_popover_destroyed),p);
  picker_present(p,0);gtk_widget_show_all(p->popover);gtk_popover_popup(GTK_POPOVER(p->popover));
  gtk_widget_grab_focus(p->search);
 }else gtk_widget_show_all(p->dialog);
}
