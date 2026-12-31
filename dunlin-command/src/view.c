#define _XOPEN_SOURCE 700
#include "language.h"
#include "view.h"
#include "../../dunlin-compact/platform/clock.h"
#include <dunlin/compact/session.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <wchar.h>
#include <locale.h>
#include <limits.h>
#include <stdio.h>

/* 先转义控制字符再按终端列宽裁剪。返回值表示预览是否容纳了全部输入。 */
static int safe_line(char *out,size_t capacity,const char *text,int cells) {
    size_t used=0;mbstate_t state={0};
    const char *end=text+strlen(text);
    while(*text && cells>0 && used+8<capacity) {
        unsigned char byte=(unsigned char)*text;
        wchar_t wide;
        size_t count=mbrtowc(&wide,text,(size_t)(end-text),&state);
        if(count==(size_t)-2) break;
        if(count>0 && count!=(size_t)-1 && ((wide>=0x80 && wide<=0x9f) ||
           wide==0x200e || wide==0x200f || (wide>=0x202a && wide<=0x202e) || (wide>=0x2066 && wide<=0x2069))) {
            if(cells<6) break;
            used+=(size_t)snprintf(out+used,capacity-used,"\\u%04x",(unsigned)wide);
            text+=count;cells-=6;memset(&state,0,sizeof state);continue;
        }
        if(count==(size_t)-1 || byte<32 || byte==127) {
            if(cells<4) break;
            used+=(size_t)snprintf(out+used,capacity-used,"\\x%02x",byte);
            text++;cells-=4;memset(&state,0,sizeof state);continue;
        }
        int width=wcwidth(wide);if(width<0) width=1;
        if(width>cells || used+count>=capacity) break;
        memcpy(out+used,text,count);used+=count;text+=count;cells-=width;
    }
    out[used]=0;
    return text==end;
}
static int terminal_ansi(FILE *file){
    const char *term=getenv("TERM");
    return isatty(fileno(file)) && term &&
        (!strncmp(term,"xterm",5) || !strncmp(term,"screen",6) || !strncmp(term,"tmux",4) ||
         !strncmp(term,"rxvt",4) || !strcmp(term,"linux") || !strncmp(term,"vt",2) || !strcmp(term,"ansi"));
}
void cli_view_locale(void){
    setlocale(LC_CTYPE,"");
    if(MB_CUR_MAX==1 && !setlocale(LC_CTYPE,"C.UTF-8")) setlocale(LC_CTYPE,"en_US.UTF-8");
}
/* 静态帮助和状态字段按终端单元折行，不将样式转义计入宽度。保留所有非空白字符。
 * 命令、审批正文和会话结果仍由各自的原始数据通路输出。 */
static int terminal_columns(FILE *file){
    struct winsize size={0};
    return !ioctl(fileno(file),TIOCGWINSZ,&size)&&size.ws_col?size.ws_col:80;
}
#ifdef __APPLE__
/* printf 的字符串宽度按字节计数。标签、前缀和折行必须使用同一种终端列宽。 */
static int text_cells(const char *text){
    const char *end=text+strlen(text);
    mbstate_t state={0};
    int total=0;
    while(text<end){
        wchar_t c;
        size_t n=mbrtowc(&c,text,(size_t)(end-text),&state);
        int w=1;
        if(n==(size_t)-1||n==(size_t)-2||!n){
            n=1;memset(&state,0,sizeof state);
        }else{
            w=wcwidth(c);
            if(w<0)w=1;
        }
        if(total>INT_MAX-w)return INT_MAX;
        total+=w;
        text+=n;
    }
    return total;
}
static void wrap_line(FILE *file,const char *p,const char *end,int width,int indent,int used,int color){
    do{
        const char *next=p,*space=NULL;
        int cells=used,word=0;
        mbstate_t state={0};
        while(next<end){
            wchar_t ch;
            size_t n=mbrtowc(&ch,next,(size_t)(end-next),&state);
            int w=1;
            if(n==(size_t)-1||n==(size_t)-2||n==0){
                n=1;memset(&state,0,sizeof state);
            }else{
                w=wcwidth(ch);
                if(w<0)w=1;
            }
            if(*next!=' ')word=1;
            else if(word)space=next;
            if(cells+w>width&&next>p)break;
            next+=n;cells+=w;
        }
        if(next<end&&space)next=space;
        if(color)fputs("\033[1;36m",file);
        fwrite(p,1,(size_t)(next-p),file);
        if(color)fputs("\033[0m",file);
        fputc('\n',file);
        p=next;
        while(p<end&&*p==' ')p++;
        if(p<end){used=indent;fprintf(file,"%*s",indent,"");}
    }while(p<end);
}
void cli_view_help(FILE *file,const char *text){
    if(!isatty(fileno(file))){fputs(text,file);return;}
    int width=terminal_columns(file);
    int color=terminal_ansi(file)&&!getenv("NO_COLOR");
    const char *chat=CLI_UI(label_chat_commands_dd0e38fe);
    for(const char *p=text;*p;){
        const char *end=p+strcspn(p,"\n");
        size_t leading=0;
        while(p+leading<end&&p[leading]==' ')leading++;
        int indent=width>=24?(int)leading+2:width>=12?2:0;
        if(indent>=width/2)indent=0;
        int heading=!leading&&p<end&&*p!='/'&&(memchr(p,':',(size_t)(end-p))||
            ((end-p)>=3&&!memcmp(end-3,"：",3))||!strncmp(p,"Dunlin Command",14)||
            !strncmp(p,chat,strlen(chat)));
        wrap_line(file,p,end,width,indent,0,color&&heading);
        p=*end?end+1:end;
    }
}
void cli_view_option(const char *command,const char *description){
    int width=terminal_columns(stderr),color=terminal_ansi(stderr)&&!getenv("NO_COLOR");
    int prefix=(int)strlen("/history [OFFSET]")+2;
    /* 空间不足时将说明另起一行，避免窄屏下每行只剩一两个单词。 */
    if(width<prefix+20||(size_t)prefix<=strlen(command)){
        wrap_line(stderr,command,command+strlen(command),width,0,0,color);
        prefix=width>4?2:0;
        fprintf(stderr,"%*s",prefix,"");
    }else{
        if(color)fputs("\033[1m",stderr);
        fprintf(stderr,"%-*s",prefix,command);
        if(color)fputs("\033[0m",stderr);
    }
    wrap_line(stderr,description,description+strlen(description),width,prefix,prefix,0);
}
/* 只让内置标签带样式，名称中的控制字符、双向标记一律显示为可读转义。 */
static void display_value(const char *text,int width,int indent,int prefix){
    size_t length=text?strlen(text):0;
    if(!length||length>(SIZE_MAX-9)/4){fputs("-\n",stderr);return;}
    size_t capacity=length*4+9;
    char *escaped=malloc(capacity);
    if(!escaped){fputs("-\n",stderr);return;}
    safe_line(escaped,capacity,text,INT_MAX);
    wrap_line(stderr,escaped,escaped+strlen(escaped),width,indent,prefix,0);
    free(escaped);
}
void cli_view_record(const char *prefix,const char *text){
    int width=terminal_columns(stderr);
    int used=text_cells(prefix);
    if(used>=width-1){
        wrap_line(stderr,prefix,prefix+strlen(prefix),width,0,0,0);
        used=0;
    }else fputs(prefix,stderr);
    display_value(text,width,width>4?2:0,used);
}
void cli_view_field(const char *label,const char *text){
    int width=terminal_columns(stderr),color=terminal_ansi(stderr)&&!getenv("NO_COLOR");
    int prefix=width>=40?14:12;
    int indent=width>=40?prefix:2;
    int label_width=text_cells(label);
    /* 窄屏给权限说明单留一行，避免拆开模式与来源。 */
    if(width<26||label_width>=prefix||(width<40&&text&&text_cells(text)>width-prefix)){
        wrap_line(stderr,label,label+strlen(label),width,0,0,color);
        prefix=0;
    }else{
        if(color)fputs("\033[1m",stderr);
        fprintf(stderr,"%s%*s",label,prefix-label_width,"");
        if(color)fputs("\033[0m",stderr);
    }
    display_value(text,width,indent,prefix);
}
#endif
static int columns(void) { return terminal_columns(stderr); }
void cli_view_init(cli_view *view,int enabled) {
    memset(view,0,sizeof *view);view->enabled=enabled;
    if(!enabled) return;
    cli_view_locale();
    view->ansi=terminal_ansi(stderr);
    view->color=view->ansi && !getenv("NO_COLOR");
}
void cli_view_clear(cli_view *view) {
    if(view->enabled && view->drawn && view->ansi) fputs("\r\033[2K",stderr);
    view->drawn=0;view->rendered[0]=0;fflush(stderr);
}
void cli_view_heading(cli_view *view,const char *text) {
    if(!view->enabled) return;
    cli_view_clear(view);
    fprintf(stderr,"\n%s%s%s\n",view->color?"\033[1;36m":"",text,view->color?"\033[0m":"");
}
static void draw(cli_view *view,int force) {
    if(!view->enabled || !view->ansi) return;
    uint64_t now=ah_os_now_ms(NULL);
    if(!force && now-view->last_draw<150) return;
    char raw[1024],line[1024];
    const char *text=view->used?view->partial:view->latest;
    if(view->executing && !view->output_seen) text=CLI_UI(label_b0345b55);
    snprintf(raw,sizeof raw,"    %s · %llus  %s",view->executing?CLI_UI(label_32c8d373):CLI_UI(label_8cf0105d),
        (unsigned long long)((now-view->started)/1000),text);
    safe_line(line,sizeof line,raw,columns()-1);
    if(!strcmp(line,view->rendered)) return;
    fprintf(stderr,"\r\033[2K%s%s%s",view->color?"\033[2m":"",line,view->color?"\033[0m":"");
    snprintf(view->rendered,sizeof view->rendered,"%s",line);
    view->drawn=1;view->last_draw=now;fflush(stderr);
}
static void append(cli_view *view,const char *data,size_t size) {
    for(size_t i=0;i<size;i++) {
        if(data[i]=='\n' || data[i]=='\r') {
            if(view->used) {memcpy(view->latest,view->partial,view->used);view->latest[view->used]=0;}
            view->used=0;view->partial[0]=0;
        } else {
            if(!data[i]) {
                if(view->used+4>=sizeof view->partial) view->used=0;
                memcpy(view->partial+view->used,"\\x00",4);view->used+=4;view->partial[view->used]=0;
                continue;
            }
            if(view->used==sizeof view->partial-1) view->used=0;
            view->partial[view->used++]=data[i];view->partial[view->used]=0;
        }
    }
}
void cli_view_activity(void *user,const char *type,const char *data,size_t size) {
    cli_view *view=user;if(!view->enabled) return;
    if(!strcmp(type,"start")) {
        cli_view_clear(view);view->executing=1;view->started=ah_os_now_ms(NULL);view->last_draw=0;
        view->used=0;view->output_seen=0;view->partial[0]=view->latest[0]=0;
        char preview[512],command[2048];
        size_t count=size<sizeof preview-1?size:sizeof preview-1;
        memcpy(preview,data,count);preview[count]=0;
        const char *suffix=count<size?" …":"";
#ifdef __APPLE__
        /* 此处仅是执行预览，完整审批内容保持原样。省略号也占用终端列宽。 */
        int limit=columns()-4;
        if(count<size||!safe_line(command,sizeof command,preview,limit)){
            safe_line(command,sizeof command,preview,limit-2);
            suffix=limit>=2?" …":"";
        }
#else
        safe_line(command,sizeof command,preview,10000);
#endif
        fprintf(stderr,"  %s$ %s%s%s\n",view->color?"\033[36m":"",command,suffix,view->color?"\033[0m":"");
        draw(view,1);
    } else if(!strcmp(type,"output")) {
        if(!view->executing || !size) return;
        int first=!view->output_seen;
        view->output_seen=1;append(view,data,size);draw(view,first);
    } else if(!strcmp(type,"tick")) {if(view->executing) draw(view,0);
    } else if(!strcmp(type,"finish")) {
        cli_view_clear(view);
        char last[1024];safe_line(last,sizeof last,view->output_seen?(view->used?view->partial:view->latest):CLI_UI(label_6bc958f1),columns()-20);
        fprintf(stderr,"    %s%s%s  %s\n",view->color?(!strcmp(data,"completed")?"\033[32m":"\033[31m"):"",data,view->color?"\033[0m":"",last);
        view->executing=0;view->used=0;view->partial[0]=view->latest[0]=0;view->started=ah_os_now_ms(NULL);fflush(stderr);
    } else if(!strcmp(type,"duplicate")) {
        cli_view_clear(view);fputs(CLI_UI(label_9c6d264f),stderr);
    }
}
void cli_view_reason(cli_view *view,const char *data,size_t size) {
    if(!view->enabled) return;
    if(view->executing) return;
    if(!view->started) view->started=ah_os_now_ms(NULL);
    int first=!view->used && !view->latest[0];
    append(view,data,size);draw(view,first);
}
void cli_view_wait(cli_view *view) {
    if(!view->enabled) return;
    if(!view->started) view->started=ah_os_now_ms(NULL);
    draw(view,0);
}
