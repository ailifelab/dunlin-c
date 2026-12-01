#ifndef DUNLIN_COPILOT_LOCAL_INDEX_H
#define DUNLIN_COPILOT_LOCAL_INDEX_H

#include "client.h"

void copilot_local_index_tick(LinuxClient *client);
void copilot_local_index_open(GtkButton *button, LinuxClient *client);

/* Called on the GTK main context. The callback borrows the returned page.
 * The owned context is released after the callback. The caller owns a
 * reference to the returned cancellable. */
GCancellable *copilot_local_query(LinuxClient *client,const char *page,
                                 void (*ready)(struct json_object *page,gpointer context),
                                 gpointer context,GDestroyNotify release);
void copilot_local_query_cancel(LinuxClient *client);
/* Ordinary chat worker before it takes the store lock. The in-flight turn owns
 * the current store and data directory. Release the returned packet with dc_free. */
char *copilot_local_prepare_turn(LinuxClient *,const char *chat,const char *input,const dc_hooks *);
/* Called with the original store lock held by the scheduled chat worker. */
char *copilot_local_goal(LinuxClient *,const char *chat,const char *settings,
                        const char *goal,int64_t revision,const dc_hooks *,const char *secret);
char *copilot_local_schedule(LinuxClient *,const char *chat,const char *settings,
                            int64_t now,const dc_hooks *,const char *secret);
char *copilot_local_execute_agent(LinuxClient *,dc_store *,const char *job,const char *settings,
                                 const char *secret,const dc_hooks *,const dc_model_vault *model_vault);
char *copilot_local_run_message(LinuxClient *,const char *chat,const char *settings,const char *input,
                               const dc_hooks *,const char *secret,const char *draft,int *committed,
                               const dc_model_vault *model_vault,const char *knowledge);
char *copilot_local_run_native(LinuxClient *,const char *chat,const char *settings,const char *input,
                              const dc_hooks *,const char *secret,int *committed);

#endif
