#include "skill_share_ui.h"
#include "dunlin/compact/json.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

UiJson *copilot_skill_share_read(const char *path){
    enum { LIMIT=65536 };
    int fd=open(path,O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC);
    if(fd<0)return NULL;
    struct stat info;
    UiJson *package=NULL;
    if(!fstat(fd,&info)&&S_ISREG(info.st_mode)&&info.st_size>=0&&info.st_size<=LIMIT){
        char *bytes=g_malloc(LIMIT+1);
        size_t used=0;
        while(used<=LIMIT){
            ssize_t count=read(fd,bytes+used,LIMIT+1-used);
            if(count<0&&errno==EINTR)continue;
            if(count<0)break;
            if(count==0){package=dunlin_json_parse(bytes,used);break;}
            used+=(size_t)count;
        }
        g_free(bytes);
    }
    close(fd);
    return package;
}

gboolean copilot_skill_share_review(GtkWindow *owner,UiJson *package,const char *title,
                                   const char *instruction,const char *action){
    GtkWidget *dialog=gtk_dialog_new_with_buttons(title,owner,GTK_DIALOG_MODAL|GTK_DIALOG_DESTROY_WITH_PARENT,
        "取消",GTK_RESPONSE_CANCEL,action,GTK_RESPONSE_ACCEPT,NULL);
    gtk_window_set_default_size(GTK_WINDOW(dialog),560,420);
    GtkWidget *area=gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *scroll=gtk_scrolled_window_new(NULL,NULL);
    GtkWidget *view=gtk_text_view_new();
    gtk_container_set_border_width(GTK_CONTAINER(area),16);
    gtk_box_pack_start(GTK_BOX(area),ui_label(instruction),FALSE,FALSE,8);
    gtk_box_pack_start(GTK_BOX(area),scroll,TRUE,TRUE,0);
    gtk_container_add(GTK_CONTAINER(scroll),view);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view),FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view),GTK_WRAP_WORD_CHAR);
    UiJson *content=ui_get(package,"content");
    GString *text=g_string_new(ui_text(content,"title"));
    g_string_append_printf(text,"\n\n适用条件\n%s",ui_text(content,"applicability"));
    const char *const keys[]={"steps","checks"};
    const char *const labels[]={"执行步骤","验证方式"};
    for(size_t i=0;i<G_N_ELEMENTS(keys);i++){
        g_string_append_printf(text,"\n\n%s",labels[i]);
        UiJson *items=ui_get(content,keys[i]);
        for(size_t row=0;row<json_object_array_length(items);row++)
            g_string_append_printf(text,"\n• %s",json_object_get_string(json_object_array_get_idx(items,row)));
    }
    g_string_append_printf(text,"\n\n内容摘要 · %s",ui_text(package,"digest"));
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),text->str,-1);
    g_string_free(text,TRUE);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog),GTK_RESPONSE_CANCEL);
    gtk_widget_show_all(dialog);
    int response=gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    return response==GTK_RESPONSE_ACCEPT;
}
