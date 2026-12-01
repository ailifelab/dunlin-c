#ifndef DUNLIN_LINUX_DEEPSEEK_H
#define DUNLIN_LINUX_DEEPSEEK_H
#include "client.h"
void copilot_deepseek_open(GtkButton *,LinuxClient *);
char *copilot_deepseek_resolve(LinuxClient *,const char *credential_id);
void copilot_kimi_open(GtkButton *,LinuxClient *);
void copilot_chatgpt_open(GtkButton *,LinuxClient *);
char *copilot_plan_resolve(LinuxClient *,const char *kind,const char *credential_id);
void copilot_deepseek_reject(LinuxClient *,const char *token);
/* Worker-only inventory read; never starts login or opens UI. malloc-owned JSON. */
char *copilot_account_models(const char *directory,const char *authentication,const char *credential_id);
#endif
