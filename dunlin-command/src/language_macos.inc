/* 宿主只在启动工作线程之前选择一次语言。SDK 不依赖环境变量、身份或全局状态。 */
#include <CoreFoundation/CFLocale.h>
#include <CoreFoundation/CFArray.h>
#include <CoreFoundation/CFString.h>
#ifdef DUNLIN_CLI_DESKTOP_SDK
#include "dunlin/desktop.h"
#include "dunlin/compact/json.h"
#endif

static int cli_language;
static int cli_language_override;

static int cli_preferred_language(void) {
    CFArrayRef preferred=CFLocaleCopyPreferredLanguages();
    if (preferred) {
        int index=-1;
        for (CFIndex i=0;index<0 && i<CFArrayGetCount(preferred);++i) {
            char tag[96];
            CFStringRef language=CFArrayGetValueAtIndex(preferred,i);
            if (CFStringGetCString(language,tag,sizeof tag,kCFStringEncodingUTF8))
                index=dc_language_index(tag);
        }
        CFRelease(preferred);
        if (index>=0) return index;
    }
    return dc_language_index("en");
}
static int cli_system_language(void) {
    const char *keys[]={"LC_ALL","LC_MESSAGES","LANG",NULL};
    for (size_t i=0;keys[i];++i) {
        const char *tag=getenv(keys[i]);
        if (!tag || !*tag) continue;
        int index=dc_language_index(tag);
        if (index>=0) return index;
        return dc_language_index("en");
    }
    return cli_preferred_language();
}

static int cli_select_language(const char *tag) {
    if (!tag) return 0;
    int system=!strcmp(tag,"system");
    int selected=system ? cli_system_language() : dc_language_preference_index(tag);
    if (selected<0) return 0;
    cli_language=selected;
    cli_language_override=1;
    return 1;
}

/* 无桌面写入权限的 MCP 桥只读取语言环境，不能为了显示帮助去打开用户数据。 */
static void cli_initialize_language(void) {
    cli_language=cli_system_language();
    cli_select_language(getenv("DUNLIN_LANGUAGE"));
}

#ifdef DUNLIN_CLI_DESKTOP_SDK
int cli_identity_language_index(const char *saved) {
    if(cli_language_override)return cli_language;
    int index=dc_language_preference_index(saved);
    if(index>=0)return index;
    /* 桌面身份与 Copilot 共享系统首选语言。终端的 LANG 可能只表示字符编码。 */
    return cli_preferred_language();
}

static void cli_identity_language(const cli_desktop_target *target) {
    /* 只读取用户明确选定且通过同一身份核对的偏好。损坏时仍可访问修复设置的命令。 */
    if (cli_language_override || !target->root || !target->expected) return;
    struct json_object *identity=cli_desktop_identity(target),*path=NULL;
    if (identity && json_object_object_get_ex(identity,"directory",&path)) {
        char *data=dc_read_macos_preferences(json_object_get_string(path),0);
        struct json_object *prefs=data ? dunlin_json_parse(data,strlen(data)) : NULL;
        struct json_object *general=NULL,*name=NULL;
        const char *tag=NULL;
        if (prefs && json_object_object_get_ex(prefs,"general",&general) &&
            json_object_object_get_ex(general,"language",&name) && json_object_is_type(name,json_type_string)) {
            tag=json_object_get_string(name);
            if(strlen(tag)!=(size_t)json_object_get_string_len(name))tag=NULL;
        }
        cli_language=cli_identity_language_index(tag);
        json_object_put(prefs);
        free(data);
    }
    json_object_put(identity);
}
#endif

const char *cli_language_code(void) {
    return dc_language_code((size_t)cli_language);
}

const char *cli_language_message(const char *source) {
    const char *text=dc_language_source(cli_language,source);
    return text?text:source;
}

/* 帮助中的语法行原样保留，固定说明逐行查表。不要在已经插入用户参数后替换文本。 */
static inline char *cli_language_help(const char *raw) {
    size_t capacity=strlen(raw)+1,used=0;
    char *result=malloc(capacity);
    if (!result) return NULL;
    while (*raw) {
        size_t n=strcspn(raw,"\n");
        char *line=strndup(raw,n);
        if (!line) {free(result);return NULL;}
        const char *text=cli_language_message(line);
        size_t bytes=strlen(text);
        if (bytes>SIZE_MAX-used-2) {free(line);free(result);return NULL;}
        if (used+bytes+2>capacity) {
            capacity=used+bytes+2;
            if (capacity<=SIZE_MAX/2) capacity*=2;
            char *larger=realloc(result,capacity);
            if (!larger) {free(line);free(result);return NULL;}
            result=larger;
        }
        memcpy(result+used,text,bytes);
        used+=bytes;
        free(line);
        raw+=n;
        if (*raw) {result[used++]='\n';++raw;}
    }
    result[used]='\0';
    return result;
}
