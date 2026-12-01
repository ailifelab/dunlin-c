#ifndef DUNLIN_LINUX_PROVIDER_MODELS_H
#define DUNLIN_LINUX_PROVIDER_MODELS_H
#include "client.h"
/* source is borrowed on the GTK UI thread; NULL uses the main window. */
void copilot_provider_models_open_from(LinuxClient *,const char *provider,GtkWidget *source);
void copilot_provider_models_open(LinuxClient *,const char *provider);
GtkWidget *copilot_provider_models_view(LinuxClient *,const char *provider,GHashTable *batch_ids,GCallback edit,gpointer edit_data);
void copilot_model_picker_open(GtkButton *,LinuxClient *);
#endif
