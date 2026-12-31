#ifndef DUNLIN_LINUX_PROVIDER_MODELS_H
#define DUNLIN_LINUX_PROVIDER_MODELS_H
#include "client.h"
/* GTK 主线程借用来源控件，未指定来源时归属主窗口。 */
void copilot_provider_models_open_from(LinuxClient *,const char *provider,GtkWidget *source);
void copilot_provider_models_open(LinuxClient *,const char *provider);
/* 控件只创建当前页，翻页不改变注册表或跨页勾选。父容器持有控件。 */
enum { COPILOT_SETTINGS_PAGE_SIZE = 10 };
typedef struct {
    GtkWidget *bar, *back, *next, *status;
    guint index;
} CopilotSettingsPager;
void copilot_settings_pager_init(CopilotSettingsPager *,GtkWidget *box,GCallback turn,gpointer data);
void copilot_settings_pager_update(CopilotSettingsPager *,guint total,const char *unit);
/* 在 GTK 主线程使用同一份注册表快照。视图自持引用，借用同一页面的服务商选择器直到视图销毁。 */
GtkWidget *copilot_provider_models_view(LinuxClient *,struct json_object *registry,const char *provider,
    GtkComboBox *group,GHashTable *batch_ids,GCallback edit,gpointer edit_data,const char *focus_id,gboolean discover);
/* 主线程借用现有视图。仅同一身份和连接在编辑完成后可以保留未提交选择，否则返回假并重建。 */
gboolean copilot_provider_models_edited(GtkWidget *view,struct json_object *registry,const char *provider,
                                       const char *focus_id,gboolean discover);
void copilot_model_picker_open(GtkButton *,LinuxClient *);
#endif
