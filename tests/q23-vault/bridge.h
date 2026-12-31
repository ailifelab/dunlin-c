#include "dunlin/plan_account.h"
#include "dunlin/deepseek_account.h"

/* 本地宿主只替换外设、浏览器、网络和密钥库。 */
dc_plan_account *q23_plan(const char *,const char *,const dc_plan_vault *,const dc_plan_http *);
dc_deepseek_account *q23_deep(const char *,const dc_deepseek_vault *,const dc_deepseek_http *);
int q23_open_url(const char *);
int q23_read(const char *,char **);
int q23_write(const char *,const char *);
int q23_migrate(const char *);
int q23_remove(const char *);
