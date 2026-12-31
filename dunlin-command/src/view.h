#ifndef DUNLIN_CLI_VIEW_H
#define DUNLIN_CLI_VIEW_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
typedef struct {
    int enabled,ansi,color,drawn,executing,output_seen;
    uint64_t started,last_draw;
    size_t used;
    char partial[512],latest[512],rendered[1024];
} cli_view;
#ifdef __APPLE__
/* 传入静态帮助或标签，文本与流只借用至同步返回，交互宿主串行输出。 */
void cli_view_help(FILE *file,const char *text);
void cli_view_field(const char *label,const char *text);
void cli_view_option(const char *command,const char *description);
void cli_view_record(const char *prefix,const char *text);
#endif
/* 在启动工作线程之前初始化多字节显示环境。 */
void cli_view_locale(void);
void cli_view_init(cli_view *,int);
void cli_view_clear(cli_view *);
void cli_view_heading(cli_view *,const char *);
void cli_view_activity(void *,const char *,const char *,size_t);
void cli_view_reason(cli_view *,const char *,size_t);
void cli_view_wait(cli_view *);
#endif
