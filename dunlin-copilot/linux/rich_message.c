#include "rich_message.h"
#include "ui.h"
#include <libxml/HTMLparser.h>
#include <string.h>
#ifdef DUNLIN_WITH_WEBKIT
#include <glib/gstdio.h>
#include <webkit2/webkit2.h>
#endif

typedef struct {
    GtkWidget *box;
    GString *markup;
    guint tables;
    guint previews;
} Document;

static void literal(GString *out, const char *text, gsize length) {
    char *safe = g_markup_escape_text(text, length);
    g_string_append(out, safe);
    g_free(safe);
}
static void inline_text(GString *out, const char *s, gsize length, guint depth) {
    const char *end = s + length, *plain = s;
    if (depth >= 8) {
        literal(out, s, length);
        return;
    }
    while (s < end) {
        gboolean matched = FALSE;
        if (*s == '\\' && end - s >= 2 && strchr("*`[]_|\\", s[1])) {
            literal(out, plain, s - plain);
            literal(out, s + 1, 1);
            s += 2;
            plain = s;
            continue;
        }
        const char *open = NULL, *close = NULL, *marker = s;
        gsize size = 1;
        if (*s == '`') {
            while (s + size < end && s[size] == '`')
                size++;
            open = "<tt>";
            close = "</tt>";
        } else if (*s == '*' || (*s == '_' && (s == plain || g_ascii_isspace(s[-1])))) {
            if (end - s >= 2 && s[1] == *s) {
                size = 2;
                open = "<b>";
                close = "</b>";
            } else {
                open = "<i>";
                close = "</i>";
            }
        } else if (*s == '[') {
            const char *label_end = g_strstr_len(s + 1, MIN(end - s - 1, 4096), "](");
            const char *address_end = label_end ? memchr(label_end + 2, ')', end - label_end - 2) : NULL;
            if (address_end && label_end > s + 1) {
                literal(out, plain, s - plain);
                g_string_append(out, "<u>");
                inline_text(out, s + 1, label_end - s - 1, depth + 1);
                g_string_append(out, "</u>");
                s = address_end + 1;
                plain = s;
                continue;
            }
        }
        if (open && end - s > (gssize)size) {
            gchar *token = g_strndup(marker, size);
            const char *stop = g_strstr_len(s + size, MIN((gsize)(end - s) - size, 4096), token);
            g_free(token);
            if (stop && stop > s + (gssize)size) {
                literal(out, plain, s - plain);
                g_string_append(out, open);
                if (*s == '`')
                    literal(out, s + size, stop - s - size);
                else
                    inline_text(out, s + size, stop - s - size, depth + 1);
                g_string_append(out, close);
                s = stop + size;
                plain = s;
                matched = TRUE;
            }
        }
        if (!matched)
            s += size;
    }
    literal(out, plain, end - plain);
}
static GtkWidget *rich_label(void) {
    GtkWidget *label = ui_label("");
    gtk_label_set_selectable(GTK_LABEL(label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 72);
    gtk_widget_set_halign(label, GTK_ALIGN_FILL);
    return label;
}
static void flush(Document *doc) {
    if (!doc->markup->len)
        return;
    while (doc->markup->len && doc->markup->str[doc->markup->len - 1] == '\n')
        g_string_truncate(doc->markup, doc->markup->len - 1);
    if (doc->markup->len) {
        GtkWidget *label = rich_label();
        gtk_label_set_markup(GTK_LABEL(label), doc->markup->str);
        gtk_box_pack_start(GTK_BOX(doc->box), label, FALSE, FALSE, 0);
    }
    g_string_truncate(doc->markup, 0);
}
static void cell(GtkWidget *grid, gint row, gint col, const gchar *text, gboolean heading,
                 gboolean markdown) {
    GtkWidget *label = rich_label();
    GString *markup = g_string_new(heading ? "<b>" : "");
    if (markdown)
        inline_text(markup, text, strlen(text), 0);
    else
        literal(markup, text, strlen(text));
    if (heading)
        g_string_append(markup, "</b>");
    gtk_label_set_markup(GTK_LABEL(label), markup->str);
    g_string_free(markup, TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 30);
    gtk_widget_set_size_request(label,110,-1);
    gtk_widget_set_valign(label, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(grid), label, col, row, 1, 1);
}
static GtkWidget *table(Document *d) {
    flush(d);
    d->tables++;
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(grid), "reply-table");
    GtkWidget *scrolled=gtk_scrolled_window_new(NULL,NULL);
    gtk_widget_set_name(scrolled,"reply-table-scroll");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),GTK_POLICY_AUTOMATIC,GTK_POLICY_NEVER);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled),TRUE);
    gtk_container_add(GTK_CONTAINER(scrolled),grid);
    GtkWidget *viewport=gtk_bin_get_child(GTK_BIN(scrolled));
    if(GTK_IS_SCROLLABLE(viewport))gtk_scrollable_set_hscroll_policy(GTK_SCROLLABLE(viewport),GTK_SCROLL_NATURAL);
    gtk_box_pack_start(GTK_BOX(d->box), scrolled, FALSE, FALSE, 0);
    return grid;
}
static GPtrArray *cells(const char *line) {
    if (!strchr(line, '|'))
        return NULL;
    GPtrArray *cols = g_ptr_array_new_with_free_func(g_free);
    GString *buf = g_string_new(NULL);
    const char *p = line;
    while (*p == ' ')
        p++;
    if (*p == '|')
        p++;
    gboolean code = FALSE, ended = FALSE;
    while (*p) {
        if (*p == '\\' && p[1] == '|') {
            g_string_append_c(buf, '|');
            p += 2;
            ended = FALSE;
            continue;
        }
        if (*p == '`')
            code = !code;
        if (*p == '|' && !code) {
            g_ptr_array_add(cols, g_strdup(g_strstrip(buf->str)));
            g_string_truncate(buf, 0);
            ended = TRUE;
        } else {
            g_string_append_c(buf, *p);
            if (!g_ascii_isspace(*p))
                ended = FALSE;
        }
        p++;
    }
    if (!ended)
        g_ptr_array_add(cols, g_strdup(g_strstrip(buf->str)));
    g_string_free(buf, TRUE);
    if (code || cols->len < 2 || cols->len > 16) {
        g_ptr_array_unref(cols);
        return NULL;
    }
    return cols;
}
static gboolean delimiter(GPtrArray *cols) {
    if (!cols)
        return FALSE;
    for (guint i = 0; i < cols->len; i++) {
        const char *v = cols->pdata[i];
        if (*v == ':')
            v++;
        guint n = 0;
        while (*v == '-') {
            n++;
            v++;
        }
        if (*v == ':')
            v++;
        if (n < 3 || *v)
            return FALSE;
    }
    return TRUE;
}
static void add_cells(GtkWidget *grid, gint row, GPtrArray *cols) {
    for (guint i = 0; i < cols->len; i++)
        cell(grid, row, i, cols->pdata[i], row == 0, TRUE);
}
static void copy_code(GtkButton *button,gpointer unused){
    (void)unused;const char *text=g_object_get_data(G_OBJECT(button),"reply.code");
    if(text)gtk_clipboard_set_text(gtk_clipboard_get_for_display(gtk_widget_get_display(GTK_WIDGET(button)),GDK_SELECTION_CLIPBOARD),text,-1);
}
static const char svg_namespace[]="http://www.w3.org/2000/svg";
static gboolean svg_start(const char *text){
    while(g_ascii_isspace(*text))text++;
    return g_str_has_prefix(text,"<svg")&&
        (g_ascii_isspace(text[4])||text[4]=='>'||text[4]=='/');
}
static gboolean listed(const xmlChar *name,const char *const *list){
    for(guint i=0;list[i];i++)if(!xmlStrcmp(name,BAD_CAST list[i]))return TRUE;
    return FALSE;
}
static gboolean local_paint(const char *value){
    if(!g_str_has_prefix(value,"url(#"))return FALSE;
    const char *id=value+5;
    if(!g_ascii_isalpha(*id)&&*id!='_')return FALSE;
    id++;
    while(*id&&(g_ascii_isalnum(*id)||strchr("_.-",*id)))id++;
    return !strcmp(id,")");
}
static gboolean passive_svg(xmlNode *node,guint depth,guint *count){
    static const char *const elements[]={"g","defs","title","desc","rect","circle","ellipse","line","polyline",
        "polygon","path","text","tspan","linearGradient","radialGradient","stop","clipPath",NULL};
    static const char *const attrs[]={"id","viewBox","width","height","preserveAspectRatio","x","y","cx","cy","r",
        "rx","ry","x1","y1","x2","y2","fx","fy","fr","d","points","transform","fill","fill-rule",
        "fill-opacity","stroke","stroke-width","stroke-opacity","stroke-linecap","stroke-linejoin",
        "stroke-miterlimit","stroke-dasharray","stroke-dashoffset","opacity","clip-path","clip-rule",
        "clipPathUnits","gradientUnits","gradientTransform","spreadMethod","offset","stop-color",
        "stop-opacity","font-size","font-weight","text-anchor","dominant-baseline","dx","dy",NULL};
    for(;node;node=node->next){
        if(node->type==XML_TEXT_NODE)continue;
        if(node->type!=XML_ELEMENT_NODE||depth>=32||++*count>600||
           (depth?!listed(node->name,elements):xmlStrcmp(node->name,BAD_CAST "svg")!=0))return FALSE;
        if(node->ns&&(node->ns->prefix||xmlStrcmp(node->ns->href,BAD_CAST svg_namespace)))return FALSE;
        if(node->nsDef&&(depth||node->nsDef->prefix||node->nsDef->next||
                         xmlStrcmp(node->nsDef->href,BAD_CAST svg_namespace)))return FALSE;
        for(xmlAttr *attribute=node->properties;attribute;attribute=attribute->next){
            if(attribute->ns||!listed(attribute->name,attrs))return FALSE;
            xmlChar *bytes=xmlNodeListGetString(node->doc,attribute->children,1);
            const char *value=bytes?(const char *)bytes:"";
            gchar *lower=g_ascii_strdown(value,-1);
            gboolean paint=!xmlStrcmp(attribute->name,BAD_CAST "fill")||
                !xmlStrcmp(attribute->name,BAD_CAST "stroke")||!xmlStrcmp(attribute->name,BAD_CAST "clip-path");
            gboolean ok=!strpbrk(value,"\\/")&&(!strstr(lower,"url")||(paint&&local_paint(value)));
            g_free(lower);xmlFree(bytes);
            if(!ok)return FALSE;
        }
        if(!passive_svg(node->children,depth+1,count))return FALSE;
    }
    return TRUE;
}
static void svg_size(GdkPixbufLoader *loader,gint width,gint height,gpointer raw){
    gboolean *valid=raw;
    *valid=width>0&&height>0&&width<=16384&&height<=16384;
    double scale=*valid?MIN(1.0,MIN(384.0/width,256.0/height)):0;
    gdk_pixbuf_loader_set_size(loader,MAX(1,(gint)(width*scale)),MAX(1,(gint)(height*scale)));
}
static GdkPixbuf *svg_pixels(const char *text){
    gsize length=strlen(text);
    if(!length||length>96*1024||strstr(text,"<!")||strstr(text,"<?"))return NULL;
    xmlDoc *doc=xmlReadMemory(text,(int)length,NULL,"UTF-8",XML_PARSE_NONET|XML_PARSE_NOERROR|XML_PARSE_NOWARNING);
    if(!doc)return NULL;
    xmlNode *root=xmlDocGetRootElement(doc);
    guint count=0;
    GdkPixbuf *result=NULL;
    if(root&&passive_svg(doc->children,0,&count)&&count){
        if(!root->ns)xmlSetNs(root,xmlNewNs(root,BAD_CAST svg_namespace,NULL));
        xmlChar *data=NULL;int size=0;
        xmlDocDumpMemoryEnc(doc,&data,&size,"UTF-8");
        GdkPixbufLoader *loader=gdk_pixbuf_loader_new_with_type("svg",NULL);
        if(loader){
            gboolean valid=FALSE;
            g_signal_connect(loader,"size-prepared",G_CALLBACK(svg_size),&valid);
            gboolean wrote=data&&size>0&&gdk_pixbuf_loader_write(loader,data,(gsize)size,NULL);
            gboolean closed=gdk_pixbuf_loader_close(loader,NULL);
            GdkPixbuf *pixels=gdk_pixbuf_loader_get_pixbuf(loader);
            if(wrote&&closed&&valid&&pixels&&gdk_pixbuf_get_width(pixels)<=384&&gdk_pixbuf_get_height(pixels)<=256)
                result=g_object_ref(pixels);
            g_object_unref(loader);
        }
        xmlFree(data);
    }
    xmlFreeDoc(doc);
    return result;
}
static gboolean draw_svg(GtkWidget *widget,cairo_t *cr,gpointer raw){
    GdkPixbuf *pixels=raw;
    double w=gdk_pixbuf_get_width(pixels),h=gdk_pixbuf_get_height(pixels);
    double available=gtk_widget_get_allocated_width(widget);
    double scale=MIN(1.0,available/w);
    cairo_translate(cr,(available-w*scale)/2,0);
    cairo_scale(cr,scale,scale);
    gdk_cairo_set_source_pixbuf(cr,pixels,0,0);
    cairo_rectangle(cr,0,0,w,h);cairo_fill(cr);
    return FALSE;
}
#ifdef DUNLIN_WITH_WEBKIT
static gchar *animation_document(const char *source){
    if(strlen(source)>64*1024||!strstr(source,"requestAnimationFrame"))return NULL;
    gchar *trimmed=g_strstrip(g_strdup(source)),*lower=g_ascii_strdown(trimmed,-1);
    GRegex *header=g_regex_new("^(?:<!doctype\\s+html\\s*>\\s*)?<html\\s*>\\s*<head\\s*>",
                              G_REGEX_CASELESS,0,NULL);
    GMatchInfo *match=NULL;
    int end=0;
    gboolean valid=g_str_has_suffix(lower,"</html>")&&strstr(lower,"<canvas")&&strstr(lower,"<script")&&
        g_regex_match(header,trimmed,0,&match)&&g_match_info_fetch_pos(match,0,NULL,&end);
    g_match_info_free(match);g_regex_unref(header);g_free(lower);
    gchar *document=NULL;
    if(valid){
        const char *policy="default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
            "img-src data:; connect-src 'none'; worker-src 'none'; object-src 'none'; base-uri 'none'; form-action 'none'";
        gchar *inner=g_strdup_printf("<!doctype html><html><head><meta charset='utf-8'>"
            "<meta http-equiv='Content-Security-Policy' content=\"%s; frame-src 'none'\">"
            "<meta http-equiv='x-dns-prefetch-control' content='off'>"
            "<script>(()=>{for(const k of ['RTCPeerConnection','webkitRTCPeerConnection','RTCDataChannel','WebTransport'])"
            "for(let o=window;o;o=Object.getPrototypeOf(o))if(o===window||Object.prototype.hasOwnProperty.call(o,k))"
            "Object.defineProperty(o,k,{value:undefined,configurable:false,writable:false});})();</script>%s",
            policy,trimmed+end);
        gchar *escaped=g_markup_escape_text(inner,-1);
        document=g_strdup_printf("<!doctype html><meta charset='utf-8'>"
            "<meta http-equiv='Content-Security-Policy' content=\"%s; frame-src about:\">"
            "<style>html,body,iframe{margin:0;width:100%%;height:100%%;border:0;display:block;overflow:hidden;background:#121826}</style>"
            "<iframe title='HTML 动画' sandbox='allow-scripts' referrerpolicy='no-referrer' "
            "allow=\"camera 'none'; microphone 'none'; geolocation 'none'; clipboard-read 'none'; clipboard-write 'none'\" "
            "srcdoc=\"%s\"></iframe>",policy,escaped);
        g_free(escaped);g_free(inner);
    }
    g_free(trimmed);
    return document;
}
typedef struct {
    GWeakRef view,notice;
    GCancellable *cancel;
    gchar *directory,*document;
} AnimationLoad;
static void animation_clear_directory(const char *path){
    GDir *dir=g_dir_open(path,0,NULL);
    if(!dir)return;
    const char *entry;
    while((entry=g_dir_read_name(dir))){
        gchar *file=g_build_filename(path,entry,NULL);g_unlink(file);g_free(file);
    }
    g_dir_close(dir);g_rmdir(path);
}
static void animation_rules(GObject *store,GAsyncResult *result,gpointer raw){
    AnimationLoad *load=raw;
    WebKitUserContentFilter *filter=webkit_user_content_filter_store_save_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(store),result,NULL);
    WebKitWebView *view=g_weak_ref_get(&load->view);
    GtkWidget *notice=g_weak_ref_get(&load->notice);
    if(view&&!g_cancellable_is_cancelled(load->cancel)){
        if(filter){
            webkit_user_content_manager_add_filter(webkit_web_view_get_user_content_manager(view),filter);
            webkit_web_view_load_html(view,load->document,NULL);
        }else if(notice)gtk_label_set_text(GTK_LABEL(notice),"无法建立动画隔离环境。");
    }
    if(filter)webkit_user_content_filter_unref(filter);
    g_clear_object(&view);g_clear_object(&notice);g_clear_object(&load->cancel);
    g_weak_ref_clear(&load->view);g_weak_ref_clear(&load->notice);
    animation_clear_directory(load->directory);g_free(load->directory);g_free(load->document);g_free(load);
}
static gboolean animation_navigation(WebKitWebView *view,WebKitPolicyDecision *decision,
                                     WebKitPolicyDecisionType type,gpointer unused){
    (void)view;(void)unused;
    if(type==WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION){
        WebKitNavigationAction *action=webkit_navigation_policy_decision_get_navigation_action(
            WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        const char *uri=webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
        if(webkit_navigation_action_get_navigation_type(action)==WEBKIT_NAVIGATION_TYPE_OTHER&&
           (g_strcmp0(uri,"about:blank")==0||g_strcmp0(uri,"about:srcdoc")==0))return FALSE;
    }
    webkit_policy_decision_ignore(decision);
    return TRUE;
}
static gboolean animation_permission(WebKitWebView *view,WebKitPermissionRequest *request,gpointer unused){
    (void)view;(void)unused;webkit_permission_request_deny(request);return TRUE;
}
static gboolean animation_failed(WebKitWebView *view,WebKitLoadEvent event,const gchar *uri,
                                 GError *error,gpointer notice){
    (void)view;(void)event;(void)uri;(void)error;
    gtk_label_set_text(GTK_LABEL(notice),"动画加载失败。可以停止后重新播放。");return TRUE;
}
static void animation_lost(WebKitWebView *view,WebKitWebProcessTerminationReason reason,gpointer notice){
    (void)view;(void)reason;gtk_label_set_text(GTK_LABEL(notice),"动画已停止。可以停止后重新播放。");
}
static void animation_stop(GtkWidget *view,gpointer cancel){
    g_cancellable_cancel(cancel);webkit_web_view_stop_loading(WEBKIT_WEB_VIEW(view));
}
static gboolean reveal_animation_control(gpointer data){
    GtkWidget *view = data;
    if (!gtk_widget_get_mapped(view))
        return G_SOURCE_REMOVE;
    GtkWidget *button = g_object_get_data(G_OBJECT(view), "animation.control");
    GtkWidget *viewport = gtk_widget_get_ancestor(button, GTK_TYPE_VIEWPORT);
    if (!viewport)
        return G_SOURCE_REMOVE;
    GtkWidget *content = gtk_bin_get_child(GTK_BIN(viewport));
    gint top, player_top;
    if (!content || !gtk_widget_translate_coordinates(button, content, 0, 0, NULL, &top) ||
        !gtk_widget_translate_coordinates(view, content, 0, 0, NULL, &player_top))
        return G_SOURCE_REMOVE;
    GtkAdjustment *scroll = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(viewport));
    double bottom = MIN(top + gtk_adjustment_get_page_size(scroll),
                        player_top + gtk_widget_get_allocated_height(view));
    gtk_adjustment_clamp_page(scroll, top, bottom);
    return G_SOURCE_REMOVE;
}
static void queue_animation_reveal(GtkWidget *view, GtkAllocation *allocation, gpointer unused){
    (void)allocation;
    (void)unused;
    g_signal_handlers_disconnect_by_func(view, G_CALLBACK(queue_animation_reveal), NULL);
    /* Wait for the enclosing transcript to finish updating its scroll bounds. */
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, reveal_animation_control,
                    g_object_ref(view), g_object_unref);
}
static void animation_start(GtkButton *button,GtkWidget *wrap,gchar *directory){
    GtkWidget *notice=g_object_get_data(G_OBJECT(wrap),"animation.notice");
    WebKitWebContext *context=webkit_web_context_new_ephemeral();
    /* Request the platform sandbox before this context can launch a renderer. */
    webkit_web_context_set_sandbox_enabled(context, TRUE);
    WebKitUserContentManager *manager=webkit_user_content_manager_new();
    WebKitWebView *view=g_object_new(WEBKIT_TYPE_WEB_VIEW,"web-context",context,"user-content-manager",manager,NULL);
    g_object_unref(context);g_object_unref(manager);
    WebKitSettings *settings=webkit_web_view_get_settings(view);
    /* The inline canvas must also paint on displays without accelerated buffers. */
    webkit_settings_set_hardware_acceleration_policy(settings,WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
    webkit_settings_set_javascript_can_open_windows_automatically(settings,FALSE);
    webkit_settings_set_javascript_can_access_clipboard(settings,FALSE);
    webkit_settings_set_media_playback_requires_user_gesture(settings,TRUE);
    const char *media[]={"enable-media-stream","enable-webrtc",NULL};
    for(guint i=0;media[i];i++)if(g_object_class_find_property(G_OBJECT_GET_CLASS(settings),media[i]))
        g_object_set(settings,media[i],FALSE,NULL);
    gtk_widget_set_name(GTK_WIDGET(view),"chat.animation.player");
    gtk_widget_set_size_request(GTK_WIDGET(view),-1,380);
    g_object_set_data(G_OBJECT(wrap),"animation.view",view);
    gtk_box_pack_start(GTK_BOX(wrap),GTK_WIDGET(view),FALSE,FALSE,0);
    gtk_box_reorder_child(GTK_BOX(wrap),GTK_WIDGET(view),1);
    g_signal_connect(view,"decide-policy",G_CALLBACK(animation_navigation),NULL);
    g_signal_connect(view,"permission-request",G_CALLBACK(animation_permission),NULL);
    g_signal_connect_object(view,"load-failed",G_CALLBACK(animation_failed),notice,0);
    g_signal_connect_object(view,"web-process-terminated",G_CALLBACK(animation_lost),notice,0);
    g_object_set_data_full(G_OBJECT(view), "animation.control", g_object_ref(button), g_object_unref);
    g_signal_connect_after(view, "size-allocate", G_CALLBACK(queue_animation_reveal), NULL);
    gtk_widget_show(GTK_WIDGET(view));gtk_button_set_label(button,"停止");
    gtk_label_set_text(GTK_LABEL(notice),"");
    AnimationLoad *load=g_new0(AnimationLoad,1);
    g_weak_ref_init(&load->view,view);g_weak_ref_init(&load->notice,notice);
    load->directory=directory;
    load->document=g_strdup(g_object_get_data(G_OBJECT(wrap),"animation.document"));
    load->cancel=g_cancellable_new();
    g_signal_connect_object(view,"destroy",G_CALLBACK(animation_stop),load->cancel,0);
    /* Keep the cancellation token alive through view destruction after load. */
    g_object_set_data_full(G_OBJECT(view),"animation.cancel",g_object_ref(load->cancel),g_object_unref);
    static const char rules[]="[{"
        "\"trigger\":{\"url-filter\":\"^http\"},\"action\":{\"type\":\"block\"}},{"
        "\"trigger\":{\"url-filter\":\"^ws\"},\"action\":{\"type\":\"block\"}},{"
        "\"trigger\":{\"url-filter\":\"^file:\"},\"action\":{\"type\":\"block\"}},{"
        "\"trigger\":{\"url-filter\":\"^ftp:\"},\"action\":{\"type\":\"block\"}}]";
    GBytes *bytes=g_bytes_new_static(rules,sizeof rules-1);
    WebKitUserContentFilterStore *store=webkit_user_content_filter_store_new(directory);
    webkit_user_content_filter_store_save(store,"offline",bytes,load->cancel,animation_rules,load);
    g_bytes_unref(bytes);g_object_unref(store);
}

#if WEBKIT_CHECK_VERSION(2,40,0)
static void probe_committed(WebKitWebView *view,WebKitLoadEvent event,gpointer committed){
    (void)view;
    if(event==WEBKIT_LOAD_COMMITTED){
        *(gboolean *)committed=TRUE;
        gtk_main_quit();
    }
}
static void probe_renderer_lost(WebKitWebView *view,WebKitWebProcessTerminationReason reason,
                                gpointer unused){
    (void)view;(void)reason;(void)unused;
    gtk_main_quit();
}
static gboolean probe_timeout(gpointer unused){
    (void)unused;
    gtk_main_quit();
    return G_SOURCE_CONTINUE;
}

typedef struct {
    GWeakRef pending;
    gchar *directory;
} AnimationProbe;

static void animation_probe_stop(GtkWidget *pending,GSubprocess *child){
    (void)pending;
    g_subprocess_force_exit(child);
}
static void animation_probe_done(GObject *source,GAsyncResult *result,gpointer raw){
    gboolean ready=g_subprocess_wait_check_finish(G_SUBPROCESS(source),result,NULL);
    AnimationProbe *probe=raw;
    GtkWidget *pending=g_weak_ref_get(&probe->pending);
    GtkWidget *wrap=pending?gtk_widget_get_parent(pending):NULL;
    if(wrap&&g_object_get_data(G_OBJECT(wrap),"animation.view")==pending){
        GtkButton *button=g_object_get_data(G_OBJECT(pending),"animation.control");
        GtkWidget *notice=g_object_get_data(G_OBJECT(wrap),"animation.notice");
        g_object_set_data(G_OBJECT(wrap),"animation.view",NULL);
        gtk_widget_destroy(pending);
        if(ready){
            animation_start(button,wrap,g_steal_pointer(&probe->directory));
        }else{
            gtk_button_set_label(button,"播放");
            gtk_label_set_text(GTK_LABEL(notice),"无法建立动画隔离环境。");
        }
    }
    g_clear_object(&pending);
    g_weak_ref_clear(&probe->pending);
    if(probe->directory)animation_clear_directory(probe->directory);
    g_free(probe->directory);
    g_free(probe);
}
#endif

int copilot_animation_probe_run(void){
#if WEBKIT_CHECK_VERSION(2,40,0)
    if(!gtk_init_check(NULL,NULL))return 1;
    WebKitWebContext *context=webkit_web_context_new_ephemeral();
    webkit_web_context_set_sandbox_enabled(context,TRUE);
    if(!webkit_web_context_get_sandbox_enabled(context)){
        g_object_unref(context);
        return 1;
    }
    WebKitWebView *view=WEBKIT_WEB_VIEW(webkit_web_view_new_with_context(context));
    g_object_ref_sink(view);
    g_object_unref(context);
    gboolean committed=FALSE;
    g_signal_connect(view,"load-changed",G_CALLBACK(probe_committed),&committed);
    g_signal_connect(view,"web-process-terminated",G_CALLBACK(probe_renderer_lost),NULL);
    guint timeout=g_timeout_add_seconds(8,probe_timeout,NULL);
    /* The probe receives no message content or identity data. */
    webkit_web_view_load_html(view,"<!doctype html><title>Dunlin preview probe</title>",NULL);
    gtk_main();
    g_source_remove(timeout);
    gtk_widget_destroy(GTK_WIDGET(view));
    g_object_unref(view);
    return committed?0:1;
#else
    return 1;
#endif
}

static void animation_close(GtkWidget *wrap,GtkButton *button){
    GtkWidget *existing=g_object_get_data(G_OBJECT(wrap),"animation.view");
    if(!existing)return;
    GtkWidget *notice=g_object_get_data(G_OBJECT(wrap),"animation.notice");
    g_object_set_data(G_OBJECT(wrap),"animation.view",NULL);
    gtk_widget_destroy(existing);
    gtk_button_set_label(button,"播放");
    gtk_label_set_text(GTK_LABEL(notice),"");
}

static void animation_toggle(GtkButton *button,gpointer raw){
    GtkWidget *wrap=raw;
    if(g_object_get_data(G_OBJECT(wrap),"animation.view")){
        animation_close(wrap,button);
        return;
    }
    GtkWidget *notice=g_object_get_data(G_OBJECT(wrap),"animation.notice");
    gchar *directory=g_dir_make_tmp("dunlin-animation-XXXXXX",NULL);
    if(!directory){gtk_label_set_text(GTK_LABEL(notice),"无法建立动画隔离环境。");return;}
#if WEBKIT_CHECK_VERSION(2,40,0)
    /* WebKit can abort its caller when the OS rejects sandbox setup. */
    gchar *executable=g_file_read_link("/proc/self/exe",NULL);
    GSubprocess *child=executable?g_subprocess_new(G_SUBPROCESS_FLAGS_NONE,NULL,executable,
                                                  DUNLIN_ANIMATION_PROBE_ARG,NULL):NULL;
    g_free(executable);
    if(!child){
        animation_clear_directory(directory);
        g_free(directory);
        gtk_label_set_text(GTK_LABEL(notice),"无法建立动画隔离环境。");
        return;
    }
    GtkWidget *pending=gtk_box_new(GTK_ORIENTATION_VERTICAL,0);
    gtk_box_pack_start(GTK_BOX(wrap),pending,FALSE,FALSE,0);
    g_object_set_data(G_OBJECT(wrap),"animation.view",pending);
    g_object_set_data_full(G_OBJECT(pending),"animation.control",g_object_ref(button),g_object_unref);
    g_signal_connect_object(pending,"destroy",G_CALLBACK(animation_probe_stop),child,0);
    gtk_button_set_label(button,"停止");
    gtk_label_set_text(GTK_LABEL(notice),"");
    AnimationProbe *probe=g_new0(AnimationProbe,1);
    probe->directory=directory;
    g_weak_ref_init(&probe->pending,pending);
    g_subprocess_wait_check_async(child,NULL,animation_probe_done,probe);
    g_object_unref(child);
#else
    animation_start(button,wrap,directory);
#endif
}
#endif
static void code(Document *d, const char *language, const char *text,gboolean closed) {
    flush(d);
    gboolean svg=language&&(!g_ascii_strcasecmp(language,"svg")||!g_ascii_strcasecmp(language,"image/svg+xml"));
    GdkPixbuf *pixels=svg&&closed&&d->previews<8?svg_pixels(text):NULL;
    GtkWidget *wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_style_context_add_class(gtk_widget_get_style_context(wrap), "reply-code");
    GtkWidget *header=gtk_box_new(GTK_ORIENTATION_HORIZONTAL,12);
#ifdef DUNLIN_WITH_WEBKIT
    gchar *animation=closed&&language&&(!g_ascii_strcasecmp(language,"html")||
        !g_ascii_strcasecmp(language,"htm")||!g_ascii_strcasecmp(language,"text/html"))?animation_document(text):NULL;
    if(animation){
        GtkWidget *toggle=gtk_button_new_with_label("播放");
        gtk_widget_set_name(toggle,"chat.animation.toggle");
        g_object_set_data_full(G_OBJECT(wrap),"animation.document",animation,g_free);
        g_signal_connect(toggle,"clicked",G_CALLBACK(animation_toggle),wrap);
        /* A retained reply can leave the window before its children are destroyed. */
        g_signal_connect_object(wrap,"unrealize",G_CALLBACK(animation_close),toggle,0);
        gtk_box_pack_end(GTK_BOX(header),toggle,FALSE,FALSE,0);
    }
#endif
    {
        GtkWidget *lang = ui_label(svg?"SVG 矢量图":language&&*language?language:"代码");
        gtk_style_context_add_class(gtk_widget_get_style_context(lang), "chat-metadata");
        gtk_box_pack_start(GTK_BOX(header), lang, TRUE, TRUE, 0);
    }
    GtkWidget *copy=gtk_button_new_with_label(svg?"复制源码":"复制代码");
    g_object_set_data_full(G_OBJECT(copy),"reply.code",g_strdup(text),g_free);g_signal_connect(copy,"clicked",G_CALLBACK(copy_code),NULL);
    gtk_box_pack_end(GTK_BOX(header),copy,FALSE,FALSE,0);gtk_box_pack_start(GTK_BOX(wrap),header,FALSE,FALSE,0);
    GtkWidget *v = gtk_label_new(NULL);
    gtk_label_set_selectable(GTK_LABEL(v),TRUE);gtk_label_set_xalign(GTK_LABEL(v),0);gtk_label_set_yalign(GTK_LABEL(v),0);
    gtk_label_set_text(GTK_LABEL(v), text);
    gtk_style_context_add_class(gtk_widget_get_style_context(v), "reply-monospace");
    GtkWidget *scrolled=gtk_scrolled_window_new(NULL,NULL);gtk_widget_set_name(scrolled,"reply-code-scroll");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),GTK_POLICY_AUTOMATIC,GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scrolled),TRUE);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scrolled),32);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scrolled),420);
    gtk_container_add(GTK_CONTAINER(scrolled),v);
#ifdef DUNLIN_WITH_WEBKIT
    if(animation){
        GtkWidget *notice=ui_label("");
        gtk_widget_set_name(notice,"chat.animation.notice");
        g_object_set_data(G_OBJECT(wrap),"animation.notice",notice);
        gtk_box_pack_start(GTK_BOX(wrap),notice,FALSE,FALSE,0);
        GtkWidget *source=gtk_expander_new("HTML 源码");
        gtk_container_add(GTK_CONTAINER(source),scrolled);
        gtk_box_pack_start(GTK_BOX(wrap),source,FALSE,FALSE,0);
        gtk_box_pack_start(GTK_BOX(d->box),wrap,FALSE,FALSE,0);
        return;
    }
#endif
    if(pixels){
        d->previews++;
        GtkWidget *preview=gtk_drawing_area_new();
        gtk_widget_set_name(preview,"reply-svg-preview");
        atk_object_set_name(gtk_widget_get_accessible(preview),"SVG 矢量图预览");
        gtk_widget_set_size_request(preview,-1,gdk_pixbuf_get_height(pixels));
        g_object_set_data_full(G_OBJECT(preview),"reply.svg.pixels",pixels,g_object_unref);
        g_signal_connect(preview,"draw",G_CALLBACK(draw_svg),pixels);
        gtk_box_pack_start(GTK_BOX(wrap),preview,FALSE,FALSE,0);
        GtkWidget *source=gtk_expander_new("查看源码");
        gtk_container_add(GTK_CONTAINER(source),scrolled);
        gtk_box_pack_start(GTK_BOX(wrap),source,FALSE,FALSE,0);
    }else{
        if(svg){
            GtkWidget *notice=ui_label(closed?"此 SVG 仅显示源码":"SVG 正在生成");
            gtk_widget_set_name(notice,"reply-svg-fallback");
            gtk_box_pack_start(GTK_BOX(wrap),notice,FALSE,FALSE,0);
        }
        gtk_box_pack_start(GTK_BOX(wrap),scrolled,FALSE,FALSE,0);
    }
    gtk_box_pack_start(GTK_BOX(d->box), wrap, FALSE, FALSE, 0);
}
static guint repeated(const char *s, char c) {
    guint n = 0;
    while (s[n] == c)
        n++;
    return n;
}
static void markdown(Document *d, const char *source) {
    gchar **lines = g_strsplit(source, "\n", -1);
    for (guint i = 0; lines[i]; i++) {
        const char *s = lines[i];
        gsize n = strlen(s);
        if (n && s[n - 1] == '\r')
            lines[i][--n] = 0;
        for (guint j = 0; j < 3 && *s == ' '; j++)
            s++;
        guint fence = (*s == '`' || *s == '~') ? repeated(s, *s) : 0;
        if (fence >= 3) {
            const char marker = *s;
            gchar *lang = g_strstrip(g_strdup(s + fence));
            GString *body = g_string_new(NULL);
            gboolean closed=FALSE;
            while (lines[i + 1]) {
                const char *next = lines[++i], *marker_start = next;
                for (guint j = 0; j < 3 && *marker_start == ' '; j++)
                    marker_start++;
                guint run = repeated(marker_start, marker);
                if (run >= fence && strspn(marker_start + run, " \t\r") == strlen(marker_start + run)){
                    closed=TRUE;
                    break;
                }
                if (body->len)
                    g_string_append_c(body, '\n');
                g_string_append(body, next);
            }
            code(d, lang, body->str,closed);
            g_free(lang);
            g_string_free(body, TRUE);
            continue;
        }
        if (d->tables < 40 && lines[i + 1] && strchr(s, '|')) {
            GPtrArray *head = cells(s), *dash = cells(lines[i + 1]);
            gboolean ok = head && delimiter(dash) && dash->len == head->len;
            if (dash)
                g_ptr_array_unref(dash);
            if (ok) {
                GtkWidget *grid = table(d);
                add_cells(grid, 0, head);
                guint col_count = head->len, row = 1;
                i++;
                while (lines[i + 1] && row < 200) {
                    GPtrArray *v = cells(lines[i + 1]);
                    if (!v)
                        break;
                    if (v->len != col_count) {
                        g_ptr_array_unref(v);
                        break;
                    }
                    add_cells(grid, row++, v);
                    g_ptr_array_unref(v);
                    i++;
                }
            }
            if (head)
                g_ptr_array_unref(head);
            if (ok)
                continue;
        }
        guint heading = repeated(s, '#');
        const char *close = "";
        if (heading >= 1 && heading <= 6 && s[heading] == ' ') {
            g_string_append(d->markup, heading == 1 ? "<span size=\"x-large\" weight=\"bold\">"
                                                    : "<span size=\"large\" weight=\"bold\">");
            close = "</span>";
            s += heading + 1;
        } else if (*s == '>' && (s[1] == ' ' || !s[1])) {
            g_string_append(d->markup, "<i>│  ");
            s += s[1] ? 2 : 1;
            close = "</i>";
        } else if ((*s == '*' || *s == '-' || *s == '+') && s[1] == ' ') {
            g_string_append(d->markup, "•  ");
            s += 2;
        } else
            s = lines[i];
        inline_text(d->markup, s, strlen(s), 0);
        g_string_append(d->markup, close);
        if (lines[i + 1])
            g_string_append_c(d->markup, '\n');
    }
    g_strfreev(lines);
}

static gboolean tag(xmlNode *node, const char *name) {
    return !xmlStrcasecmp(node->name, BAD_CAST name);
}
static void html_nodes(Document *d, xmlNode *node, guint depth);
static guint html_rows(GtkWidget *grid, xmlNode *node, guint row, guint depth) {
    if (depth > 4)
        return row;
    for (; node && row < 200; node = node->next) {
        if (node->type != XML_ELEMENT_NODE)
            continue;
        if (tag(node, "thead") || tag(node, "tbody") || tag(node, "tfoot")) {
            row = html_rows(grid, node->children, row, depth + 1);
            continue;
        }
        if (!tag(node, "tr"))
            continue;
        guint col = 0;
        for (xmlNode *t = node->children; t && col < 16; t = t->next) {
            if (!tag(t, "th") && !tag(t, "td"))
                continue;
            xmlChar *text = xmlNodeGetContent(t);
            if (text) {
                cell(grid, row, col++, (const char *)text, tag(t, "th"), FALSE);
                xmlFree(text);
            }
        }
        row++;
    }
    return row;
}
static void html_nodes(Document *d, xmlNode *node, guint depth) {
    if (depth > 64)
        return;
    for (; node; node = node->next) {
        if (node->type == XML_TEXT_NODE) {
            if (node->content)
                literal(d->markup, (const char *)node->content, xmlStrlen(node->content));
            continue;
        }
        if (node->type != XML_ELEMENT_NODE)
            continue;
        if (tag(node, "script") || tag(node, "style") || tag(node, "head") || tag(node, "iframe") ||
            tag(node, "object") || tag(node, "svg"))
            continue;
        if (tag(node, "table") && d->tables < 40) {
            GtkWidget *grid = table(d);
            html_rows(grid, node->children, 0, 0);
            continue;
        }
        if (tag(node, "pre")) {
            xmlChar *text = xmlNodeGetContent(node);
            code(d, "", (const char *)(text ? text : BAD_CAST ""),TRUE);
            xmlFree(text);
            continue;
        }
        if (tag(node, "br")) {
            g_string_append_c(d->markup, '\n');
            continue;
        }
        if (tag(node, "img")) {
            xmlChar *alt = xmlGetProp(node, BAD_CAST "alt");
            if (alt) {
                literal(d->markup, (const char *)alt, xmlStrlen(alt));
                xmlFree(alt);
            }
            continue;
        }
        const char *open = "", *close = "";
        gboolean line = FALSE;
        if (tag(node, "p") || tag(node, "div") || tag(node, "li") || tag(node, "blockquote"))
            line = TRUE;
        if (tag(node, "li"))
            open = "•  ";
        if (tag(node, "strong") || tag(node, "b")) {
            open = "<b>";
            close = "</b>";
        } else if (tag(node, "em") || tag(node, "i") || tag(node, "blockquote")) {
            open = "<i>";
            close = "</i>";
        } else if (tag(node, "code")) {
            open = "<tt>";
            close = "</tt>";
        } else if (tag(node, "a") || tag(node, "u")) {
            open = "<u>";
            close = "</u>";
        } else if (tag(node, "del") || tag(node, "s")) {
            open = "<s>";
            close = "</s>";
        } else if (strlen((const char *)node->name) == 2 && node->name[0] == 'h' && node->name[1] >= '1' &&
                   node->name[1] <= '6') {
            open = node->name[1] == '1' ? "<span size=\"x-large\" weight=\"bold\">"
                                        : "<span size=\"large\" weight=\"bold\">";
            close = "</span>";
            line = TRUE;
        }
        /* Keep nested cells/code blocks outside markup runs in malformed rich HTML. */
        if (*open && *close) {
            Document sub = {.box=d->box,.markup=g_string_new(NULL),.tables=d->tables};
            html_nodes(&sub, node->children, depth + 1);
            d->tables = sub.tables;
            g_string_append(d->markup, open);
            g_string_append(d->markup, sub.markup->str);
            g_string_append(d->markup, close);
            g_string_free(sub.markup, TRUE);
        } else {
            g_string_append(d->markup, open);
            html_nodes(d, node->children, depth + 1);
        }
        if (line)
            g_string_append_c(d->markup, '\n');
    }
}
static gboolean html_source(const char *s) {
    while (g_ascii_isspace(*s))
        s++;
    if (*s++ != '<')
        return FALSE;
    const char *names[] = {"!doctype", "html",       "body",   "article", "section", "div", "p",    "h1",
                           "h2",       "h3",         "h4",     "h5",      "h6",      "pre", "ul",   "ol",
                           "table",    "blockquote", "strong", "b",       "em",      "i",   "span", NULL};
    for (guint i = 0; names[i]; i++) {
        gsize n = strlen(names[i]);
        if (!g_ascii_strncasecmp(s, names[i], n) && (s[n] == '>' || g_ascii_isspace(s[n])))
            return TRUE;
    }
    return FALSE;
}
GtkWidget *copilot_rich_message_new(const gchar *source) {
    Document d = {.box=gtk_box_new(GTK_ORIENTATION_VERTICAL, 7),.markup=g_string_new(NULL)};
    gtk_widget_set_name(d.box, "rich-reply");
    gtk_style_context_add_class(gtk_widget_get_style_context(d.box), "chat-body");
    gchar *valid = g_utf8_make_valid(source ? source : "", -1);
    gchar *out = valid;
    for (gchar *p = valid; *p; p++) {
        if ((guchar)*p >= 0x20 || *p == '\n' || *p == '\t' || *p == '\r')
            *out++ = *p;
    }
    *out = 0;
    gsize len = out - valid;
    htmlDocPtr html = NULL;
#ifdef DUNLIN_WITH_WEBKIT
    gchar *animation=len<=64*1024&&html_source(valid)?animation_document(valid):NULL;
    if(animation){g_free(animation);code(&d,"html",valid,TRUE);}
    else
#endif
    {
    if (len <= 1024 * 1024 && html_source(valid))
        html = htmlReadMemory(valid, (int)len, NULL, "UTF-8",
                              HTML_PARSE_NONET | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING |
                                  HTML_PARSE_COMPACT);
    if (html) {
        html_nodes(&d, xmlDocGetRootElement(html), 0);
        xmlFreeDoc(html);
    } else if (len <= 1024 * 1024 && svg_start(valid))
        code(&d,"svg",valid,TRUE);
    else if (len <= 1024 * 1024)
        markdown(&d, valid);
    else
        literal(d.markup, valid, len);
    }
    flush(&d);
    g_string_free(d.markup, TRUE);
    g_free(valid);
    return d.box;
}
void copilot_chat_style(GtkWidget *root) {
    GdkScreen *screen = gtk_widget_get_screen(root);
    if (g_object_get_data(G_OBJECT(screen), "dunlin-chat-style"))
        return;
    GtkCssProvider *provider = gtk_css_provider_new();
    const char css[] =
        ".chat-title { font-size:18pt; font-weight:bold; } "
        ".chat-body, #chat-input { font-size:14pt; } .chat-metadata { font-size:13pt; } "
        ".chat-text-small .chat-body, .chat-text-small #chat-input { font-size:13pt; } "
        ".chat-text-small .chat-metadata { font-size:12pt; } "
        ".chat-text-large .chat-body, .chat-text-large #chat-input { font-size:18pt; } "
        ".chat-text-large .chat-metadata { font-size:16pt; } .reply-table { font-size:93%; } "
        ".chat-incoming, .chat-outgoing { border-radius:10px; } .chat-incoming > border, .chat-outgoing > "
        "border { border-color:alpha(@theme_fg_color,.18); border-radius:10px; } "
        ".chat-incoming { background-color:alpha(@theme_fg_color,.045); } .chat-outgoing { "
        "background-color:alpha(@theme_selected_bg_color,.12); } "
        ".reply-code,.reply-table { padding:6px; border-radius:5px; "
        "background-color:alpha(@theme_fg_color,.07); } "
        ".reply-monospace { font-family:monospace; font-size:93%; } .composer { box-shadow:0 2px 4px alpha(black,.13); "
        "border-radius:6px; }";
    gtk_css_provider_load_from_data(provider, css, -1, NULL);
    gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(provider),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_set_data_full(G_OBJECT(screen), "dunlin-chat-style", provider, g_object_unref);
}
