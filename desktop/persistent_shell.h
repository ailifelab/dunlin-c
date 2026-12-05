#ifndef DUNLIN_DESKTOP_PERSISTENT_SHELL_H
#define DUNLIN_DESKTOP_PERSISTENT_SHELL_H
#include "background_jobs.h"
#ifdef __APPLE__
#include "../dunlin-compact/platform/macos/workspace_local_bundle.h"
#endif

typedef struct dc_shell_pool dc_shell_pool;
typedef struct {
    const ah_tool_service *base;
    dc_file_history_run *turn;
    const char *root;
    uint64_t device,inode;
#ifdef __APPLE__
    /* Borrowed during this turn; start copies authenticated helper paths.
     * NULL keeps the tools available for typed executor-unavailable guidance. */
    const workspace_local_bundle *local_helper;
#endif
} dc_shell_tools_run;
#if defined(__linux__) || defined(__APPLE__)
dc_shell_pool *dc_shell_pool_open(void);
dc_shell_pool *dc_shell_pool_retain(dc_shell_pool *);
void dc_shell_pool_close(dc_shell_pool *);
int dc_shell_drop_chat(dc_shell_pool *,const char *);
int dc_shell_tools(dc_shell_tools_run *,ah_tool_service *);
int dc_shell_tool_effect(const char *);
#else
static inline dc_shell_pool *dc_shell_pool_open(void){return NULL;}
static inline dc_shell_pool *dc_shell_pool_retain(dc_shell_pool *p){return p;}
static inline void dc_shell_pool_close(dc_shell_pool *p){(void)p;}
static inline int dc_shell_drop_chat(dc_shell_pool *p,const char *chat){(void)p;(void)chat;return 1;}
static inline int dc_shell_tools(dc_shell_tools_run *r,ah_tool_service *out){(void)r;(void)out;return 0;}
static inline int dc_shell_tool_effect(const char *name){(void)name;return 0;}
#endif
#endif
