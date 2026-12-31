#ifndef DUNLIN_HOOKS_H
#define DUNLIN_HOOKS_H

/* Callbacks are synchronous, borrowed for a run; do not reenter its writer.
 * chat.commit notifies only a durable append: {chat,run,through,settlesModel}.
 * through is the last canonical sequence (including hidden messages), usable
 * with a separate dc_read_view chat.messages prefix read. Never replay effects. */
typedef struct {void *user;void (*event)(void *,const char *,const char *);int (*approve)(void *,const char *,const char *);int (*cancelled)(void *);} dc_hooks;

#endif
