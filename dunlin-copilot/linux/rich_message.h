#ifndef DUNLIN_LINUX_RICH_MESSAGE_H
#define DUNLIN_LINUX_RICH_MESSAGE_H

#include <gtk/gtk.h>

/* Presentation only. History, copy-source and search retain the original message. */
GtkWidget *copilot_rich_message_new(const gchar *source);
void copilot_chat_style(GtkWidget *root);

#ifdef DUNLIN_WITH_WEBKIT
#define DUNLIN_ANIMATION_PROBE_ARG "--probe-animation-sandbox"
int copilot_animation_probe_run(void);
#endif

#endif
