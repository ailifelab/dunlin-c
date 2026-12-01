/* Native presentation only. Dimensions follow macOS WorkspaceView/SettingsView. */
#include "ui.h"
static void center_allocate(GtkWidget *box,GtkAllocation *allocation,gpointer width){
 GList *children=gtk_container_get_children(GTK_CONTAINER(box));if(children){GtkWidget *child=children->data;gint inset=MAX(16,(allocation->width-GPOINTER_TO_INT(width))/2);if(gtk_widget_get_margin_start(child)!=inset){gtk_widget_set_margin_start(child,inset);gtk_widget_set_margin_end(child,inset);}}g_list_free(children);
}
GtkWidget *ui_centered(GtkWidget *child,gint maximum){
 GtkWidget *box=gtk_box_new(GTK_ORIENTATION_VERTICAL,0);gtk_box_pack_start(GTK_BOX(box),child,TRUE,TRUE,0);gtk_widget_set_hexpand(box,TRUE);g_signal_connect(box,"size-allocate",G_CALLBACK(center_allocate),GINT_TO_POINTER(maximum));return box;
}
static void palette_changed(GtkSettings *settings,GParamSpec *pspec,GtkCssProvider *provider){
 (void)pspec;gboolean dark=FALSE;gchar *name=NULL;g_object_get(settings,"gtk-application-prefer-dark-theme",&dark,"gtk-theme-name",&name,NULL);dark=dark||(name&&g_strrstr(name,"dark"));g_free(name);
 const char *light="@define-color theme_bg_color #f7f8fa;@define-color theme_base_color #ffffff;@define-color theme_fg_color #222326;@define-color theme_text_color #222326;@define-color theme_selected_bg_color #007aff;@define-color theme_selected_fg_color #ffffff;.mac-sidebar {background-image:linear-gradient(155deg,alpha(#ffffff,.90),alpha(#e4ecf8,.84),alpha(#e8e3f2,.91));} .chat-workspace {background:#ffffff;}";
 const char *night="@define-color theme_bg_color #1b1d21;@define-color theme_base_color #2a2e35;@define-color theme_fg_color #eeeeef;@define-color theme_text_color #eeeeef;@define-color theme_selected_bg_color #0a84ff;@define-color theme_selected_fg_color #ffffff;.mac-sidebar {background-image:linear-gradient(155deg,alpha(#3c4351,.94),alpha(#252c37,.96),alpha(#302d3c,.94));} .chat-workspace {background:#101113;}";
 gtk_css_provider_load_from_data(provider,dark?night:light,-1,NULL);
}
void ui_presentation_style(GtkWidget *root){
 GdkScreen *screen=gtk_widget_get_screen(root);if(g_object_get_data(G_OBJECT(screen),"dunlin-macos-presentation"))return;
 GtkCssProvider *palette=gtk_css_provider_new();GtkSettings *settings=gtk_settings_get_for_screen(screen);palette_changed(settings,NULL,palette);gtk_style_context_add_provider_for_screen(screen,GTK_STYLE_PROVIDER(palette),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION-1);g_signal_connect_object(settings,"notify::gtk-application-prefer-dark-theme",G_CALLBACK(palette_changed),palette,0);g_signal_connect_object(settings,"notify::gtk-theme-name",G_CALLBACK(palette_changed),palette,0);g_object_set_data_full(G_OBJECT(screen),"dunlin-macos-palette",palette,g_object_unref);
 const char *css=
 "window {font-family:'SF Pro Text','Inter','Noto Sans CJK SC',sans-serif;font-size:13px;background-color:@theme_bg_color;color:@theme_fg_color;}"
 "label {color:inherit;} popover,menu {background-color:@theme_base_color;color:@theme_fg_color;}"
 "button,entry,spinbutton,combobox button {background-image:none;background-color:@theme_base_color;color:@theme_fg_color;border-color:alpha(@theme_fg_color,.14);}"
 "button:disabled,entry:disabled {color:alpha(@theme_fg_color,.4);} .dim-label {opacity:1;color:alpha(@theme_fg_color,.6);}"
 "list,row,treeview {background-color:@theme_base_color;color:@theme_fg_color;} row:selected {background-color:alpha(@theme_selected_bg_color,.16);color:@theme_fg_color;}"
 ".mac-sidebar {border-right:1px solid alpha(@theme_fg_color,.09);padding:0;}"
 ".mac-sidebar-title {font-size:20px;font-weight:600;margin:22px 24px 18px;}"
 ".mac-sidebar button {transition:none;background:transparent;border:0;box-shadow:none;text-shadow:none;border-radius:8px;padding:7px 12px;min-height:20px;}"
 ".mac-sidebar button:hover {background:alpha(@theme_fg_color,.055);}"
 ".mac-sidebar treeview {background:transparent;border:0;padding:0 12px;}"
 ".mac-sidebar treeview:selected {background:alpha(@theme_selected_bg_color,.14);color:@theme_fg_color;border-radius:8px;}"
 ".mac-sidebar treeview.view {font-size:13px;} .mac-sidebar treeview.view * {padding:5px 0;}"
 ".mac-avatar {background:#252525;color:white;border-radius:8px;padding:6px 9px;font-size:17px;font-weight:600;}"
 ".mac-tool-card {background:alpha(@theme_fg_color,.025);border:0;border-radius:10px;padding:12px 16px;min-height:38px;}"
 ".status-completed {color:#49b963;} .status-denied {color:#df8b28;} .status-unknown {color:alpha(@theme_fg_color,.6);}"
 ".mac-project-card {background:alpha(@theme_fg_color,.035);border:0;border-radius:13px;padding:20px;} .mac-project-card:hover {background:alpha(@theme_selected_bg_color,.06);}"
 ".mac-toolbar {padding:8px 20px;min-height:36px;border-bottom:1px solid alpha(@theme_fg_color,.08);}"
 ".mac-toolbar button {border-radius:18px;box-shadow:none;background:alpha(@theme_fg_color,.025);border:1px solid alpha(@theme_fg_color,.08);padding:5px 10px;}"
 ".mac-toolbar .chat-title {font-size:16px;font-weight:600;}"
 ".page-title {font-size:24px;font-weight:600;margin-bottom:8px;}"
 ".mac-settings-sidebar {padding:24px 15px;} .mac-settings-sidebar button {padding:5px 23px;min-height:20px;border-radius:8px;}"
 ".mac-settings-sidebar button:checked {background:alpha(@theme_selected_bg_color,.16);font-weight:600;color:@theme_fg_color;}"
 ".mac-settings-sidebar .mac-sidebar-title {margin:0 15px 20px;font-size:24px;}"
 ".mac-settings-content {background:@theme_bg_color;}"
 ".mac-section-heading {font-size:14px;font-weight:600;}"
 ".mac-card {border:1px solid alpha(@theme_fg_color,.09);border-radius:12px;background:alpha(@theme_base_color,.88);padding:12px 20px;}"
 ".mac-card button,button {border-radius:7px;box-shadow:none;min-height:20px;}"
 "entry,spinbutton,combobox button {border-radius:6px;min-height:22px;box-shadow:none;}"
 ".chat-body,#chat-input {font-size:14px;} .chat-metadata {font-size:12px;color:alpha(@theme_fg_color,.6);}"
 ".chat-text-small .chat-body,.chat-text-small #chat-input {font-size:13px;}"
 ".chat-text-large .chat-body,.chat-text-large #chat-input {font-size:18px;}"
 ".chat-incoming {background:@theme_base_color;border-radius:14px;}"
 ".chat-incoming>border {border:1px solid alpha(@theme_fg_color,.12);border-radius:14px;}"
 ".chat-outgoing {background:alpha(@theme_fg_color,.045);border-radius:14px;}"
 ".chat-outgoing>border {border:0;border-radius:14px;}"
 ".composer {background:@theme_base_color;border-radius:12px;box-shadow:0 3px 9px alpha(black,.07);}"
 ".composer>border {border:1px solid alpha(@theme_fg_color,.14);border-radius:12px;}"
 ".composer textview,.composer textview text {background:transparent;}"
 ".composer button,.composer combobox button {background:alpha(@theme_fg_color,.035);border:0;padding:5px 8px;}"
 ".composer button.suggested-action {background:@theme_selected_bg_color;color:@theme_selected_fg_color;}"
 ".composer separator {background:alpha(@theme_fg_color,.12);min-height:1px;}";
 GtkCssProvider *provider=gtk_css_provider_new();GError *error=NULL;
 if(!gtk_css_provider_load_from_data(provider,css,-1,&error)){g_warning("Presentation CSS: %s",error->message);g_clear_error(&error);}
 gtk_style_context_add_provider_for_screen(screen,GTK_STYLE_PROVIDER(provider),GTK_STYLE_PROVIDER_PRIORITY_APPLICATION+2);g_object_set_data_full(G_OBJECT(screen),"dunlin-macos-presentation",provider,g_object_unref);
}
