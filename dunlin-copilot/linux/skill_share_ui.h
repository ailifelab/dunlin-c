#ifndef DUNLIN_GTK_SKILL_SHARE_UI_H
#define DUNLIN_GTK_SKILL_SHARE_UI_H

#include "ui.h"

UiJson *copilot_skill_share_read(const char *path);
gboolean copilot_skill_share_review(GtkWindow *owner,UiJson *package,const char *title,
                                   const char *instruction,const char *action);

#endif
