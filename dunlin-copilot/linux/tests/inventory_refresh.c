#include "../provider_models.c"
#include <assert.h>
static int connections,reads,fail;static const char *mode;
void copilot_deepseek_open(GtkButton *b,LinuxClient *c){(void)b;(void)c;connections++;}
void copilot_kimi_open(GtkButton *b,LinuxClient *c){copilot_deepseek_open(b,c);}
void copilot_chatgpt_open(GtkButton *b,LinuxClient *c){copilot_deepseek_open(b,c);}
char *copilot_account_models(const char *dir,const char *auth,const char *id){assert(!strcmp(dir,"/owned")&&!strcmp(auth,mode)&&!strcmp(id,"owned-ref"));reads++;if(fail)return g_strdup(!strcmp(auth,"deepseek-account")?"{\"ok\":false,\"error\":\"account_models_timeout\",\"httpStatus\":0,\"transportCode\":28}":"{\"ok\":false,\"error\":\"fixture_network_failure\"}");return g_strdup("{\"ok\":true,\"models\":[{\"id\":\"new\",\"name\":\"Loaded model\"}]}");}
gchar *copilot_provider_credential(LinuxClient *c,J *p){(void)c;(void)p;return g_strdup("");}
char *dc_list_models(const char *cfg,const char *secret,const dc_hooks *h){(void)cfg;(void)secret;(void)h;reads++;if(fail)return g_strdup("{\"ok\":false,\"error\":\"fixture_network_failure\"}");return g_strdup("{\"ok\":true,\"models\":[{\"id\":\"new\",\"name\":\"Loaded model\"}]}");}
void dc_free(void *p){g_free(p);}
GtkWidget *ui_label(const char *text){return gtk_label_new(text);}
GtkWidget *ui_button(GtkWidget *box,const char *text,GCallback cb,gpointer data){GtkWidget *b=gtk_button_new_with_label(text);gtk_box_pack_start(GTK_BOX(box),b,FALSE,FALSE,0);g_signal_connect(b,"clicked",cb,data);return b;}
void ui_clear(GtkWidget *box){GList *a=gtk_container_get_children(GTK_CONTAINER(box));for(GList *p=a;p;p=p->next)gtk_widget_destroy(p->data);g_list_free(a);}
const char *ui_text(J *j,const char *k){J *v=NULL;if(j)json_object_object_get_ex(j,k,&v);return json_object_is_type(v,json_type_string)?json_object_get_string(v):"";}
J *ui_get(J *j,const char *k){J *v=NULL;if(j)json_object_object_get_ex(j,k,&v);return v;}
void ui_string(J *j,const char *k,const char *v){json_object_object_add(j,k,json_object_new_string(v));}
J *ui_op(const char *op){J *j=json_object_new_object();ui_string(j,"op",op);return j;}
J *ui_call(LinuxClient *c,UiRoute route,J *q){(void)c;(void)route;json_object_put(q);J *j=json_object_new_object(),*a=json_object_new_array(),*p=json_object_new_object();ui_string(p,"id","owned");ui_string(p,"authentication",mode);json_object_array_add(a,p);json_object_object_add(j,"providers",a);return j;}
int main(int argc,char **argv){gtk_init(&argc,&argv);const char *modes[]={"deepseek-account","kimi-account","chatgpt-account","none","bearer"};for(unsigned i=0;i<10;i++){mode=modes[i%5];fail=i>=5;LinuxClient c={0};c.data_dir="/owned";Inventory *u=g_new0(Inventory,1);u->refs=1;u->c=&c;u->directory=g_strdup(c.data_dir);u->provider=json_object_new_object();ui_string(u->provider,"id","owned");ui_string(u->provider,"credentialID","owned-ref");ui_string(u->provider,"authentication",mode);u->base=json_object_new_object();u->selected=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL);g_hash_table_add(u->selected,g_strdup("kept"));u->rows=gtk_box_new(GTK_ORIENTATION_VERTICAL,0);u->notice=ui_label("");u->save=gtk_button_new();u->refresh=gtk_button_new();refresh(NULL,u);refresh(NULL,u);gint64 until=g_get_monotonic_time()+3000000;while(u->working&&g_get_monotonic_time()<until){g_main_context_iteration(NULL,FALSE);g_usleep(1000);}assert(connections==0);assert(!u->working&&reads==(int)i+1&&count(u->inventory)==(fail?0:1)&&g_hash_table_contains(u->selected,"kept"));assert(gtk_widget_get_sensitive(u->save)&&gtk_widget_get_sensitive(u->refresh));
 if(fail)g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(u->notice)),==,i==5?
    "读取 DeepSeek 账号模型列表超时，原选择保留。请检查网络后刷新。":
    "无法读取模型列表，原选择保留。请重试或手动添加模型。");
 release(u);}puts("PASS actual GTK inventory refresh stays inline for3 accounts/API/local; timeout is distinct, failed refresh retains selection; duplicate clicks coalesced; buttons restored");}

void copilot_settings_refresh(LinuxClient *c){(void)c;}
