#ifdef __APPLE__
#include "dunlin/desktop_language.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dunlin_languages.inc"

#define COUNT(x) (sizeof(x) / sizeof((x)[0]))

size_t dc_language_count(void) { return COUNT(language_codes); }

const char *dc_language_code(size_t i) {
    return i < dc_language_count() ? language_codes[i] : NULL;
}

const char *dc_language_name(size_t i) {
    return i < dc_language_count() ? language_names[i] : NULL;
}

/* 不使用 setlocale 或区域相关的大小写转换，不改变 JSON 中小数和日期的读写。 */
int dc_language_index(const char *tag) {
    if (!tag || !*tag) return -1;
    char name[96];
    size_t n = strcspn(tag, ".@");
    if (!n || n >= sizeof name) return -1;
    for (size_t i = 0; i < n; ++i) {
        char c = tag[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c == '_') c = '-';
        if (c == '-') {
            if (!i || name[i-1] == '-' || i+1 == n) return -1;
        } else if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9')) return -1;
        name[i] = c;
    }
    name[n] = '\0';
    char *next = strchr(name, '-');
    if (next) *next++ = '\0';
    if (!strcmp(name, "c") || !strcmp(name, "posix") || !strcmp(name, "en")) return LANG_EN;
    if (!strcmp(name, "es")) return LANG_ES;
    if (strcmp(name, "zh")) return -1;
    int result = LANG_ZH_HANS;
    while (next) {
        char *part = next;
        next = strchr(part, '-');
        if (next) *next++ = '\0';
        if (strlen(part) == 1) break;
        /* 显式文字系统优先于地区，例如在香港使用简体中文。 */
        if (!strcmp(part, "hans")) return LANG_ZH_HANS;
        if (!strcmp(part, "hant")) return LANG_ZH_HANT;
        if (!strcmp(part, "tw") || !strcmp(part, "hk") || !strcmp(part, "mo"))
            result = LANG_ZH_HANT;
    }
    return result;
}

int dc_language_preference_index(const char *code) {
    if (!code || !*code) return -1;
    if (!strcmp(code,"en-US") || !strcmp(code,"en-GB") || !strcmp(code,"en-AU")) return LANG_EN;
    for (size_t i=0; i<dc_language_count(); ++i)
        if (!strcmp(code,language_codes[i])) return (int)i;
    return -1;
}

static int compare_key(const void *key, const void *entry) {
    return strcmp(key, ((const language_entry *)entry)->name);
}

static const char *lookup(size_t index, const char *key, const language_entry *rows, size_t count) {
    if (index >= dc_language_count() || !key || !*key) return NULL;
    const language_entry *found = bsearch(key, rows, count, sizeof *rows, compare_key);
    return found ? language_values[found->row][index] : NULL;
}

const char *dc_language_text(size_t index, const char *key) {
    return lookup(index, key, language_keys, COUNT(language_keys));
}

const char *dc_language_source(size_t index, const char *source) {
    return lookup(index, source, language_sources, COUNT(language_sources));
}

const char *dc_language_source_key(const char *source) {
    if (!source || !*source) return NULL;
    const language_entry *found = bsearch(source, language_sources, COUNT(language_sources),
                                          sizeof *language_sources, compare_key);
    return found ? language_keys[found->row].name : NULL;
}

/* 回执只含受限的宿主格式，单次投影不回写状态。参数复制后不再当作模板解释。 */
static char *copy_part(const char *text,size_t length) {
    char *out=malloc(length+1);
    if(out){memcpy(out,text,length);out[length]=0;}
    return out;
}

static char *render_feedback(size_t index,const char *line,unsigned depth);

static char *feedback_argument(size_t index,char kind,const char *text,size_t length,unsigned depth) {
    if(!length)return NULL;
    if(kind=='i'||kind=='c'){
        if(length>20||strspn(text,"0123456789")!=length)return NULL;
        if(kind=='c'&&(length!=3||(*text!='4'&&*text!='5')))return NULL;
    }
    char *part=copy_part(text,length);
    if(!part)return NULL;
    /* t 是文件名、失败后模型公开说明等原始值，不做查表或递归展开。 */
    if(kind=='t'||kind=='i'||kind=='c')return part;
    char *translated=NULL;
    if(kind=='l'){
        const char *label=dc_language_source(index,part);
        if(label)translated=copy_part(label,strlen(label));
    }else if(depth<3){
        translated=render_feedback(index,part,depth+1);
    }
    /* p 允许未知的原始诊断，r 则要求子表达式也完整匹配。 */
    if(!translated&&kind=='p')return part;
    free(part);
    return translated;
}

static char *feedback_interpolate(const char *format,char *const args[],size_t count){
    /* 编译器已经核对槽位数量和每个语言的重排。保留运行时的边界检查。 */
    size_t size=strlen(format)+1;
    for(size_t i=0;i<count;i++){
        size_t n=strlen(args[i]);
        if(n>SIZE_MAX-size)return NULL;
        size+=n;
    }
    char *result=malloc(size);
    if(!result)return NULL;
    size_t used=0;
    for(const char *p=format;*p;){
        if(p[0]=='{'&&p[1]>='0'&&p[1]<='4'&&p[2]=='}'){
            size_t at=(size_t)(p[1]-'0');
            if(at>=count){free(result);return NULL;}
            size_t n=strlen(args[at]);
            if(n>=size-used){free(result);return NULL;}
            memcpy(result+used,args[at],n);
            used+=n;p+=3;
        }else{
            if(used>=size-1){free(result);return NULL;}
            result[used++]=*p++;
        }
    }
    result[used]=0;
    return result;
}

static char *render_feedback(size_t index,const char *line,unsigned depth) {
    const char *direct=dc_language_source(index,line);
    if(direct)return copy_part(direct,strlen(direct));
    for(size_t i=0;i<COUNT(language_feedback);i++){
        const feedback_pattern *rule=language_feedback+i;
        size_t prefix=strlen(rule->parts[0]),count=strlen(rule->fields);
        if(strncmp(line,rule->parts[0],prefix))continue;
        const char *start=line+prefix;
        char *args[5]={0},*out=NULL;
        size_t j=0;
        for(;j<count;j++){
            const char *separator=rule->parts[j+1];
            const char *end=*separator?strstr(start,separator):start+strlen(start);
            if(!end)break;
            /* 路径含有相同的分隔符时可能无法消歧。保留原文，避免改写其中的字节。 */
            const char *next=end+strlen(separator);
            if(*separator&&rule->fields[j]=='t'&&strstr(next,separator))break;
            args[j]=feedback_argument(index,rule->fields[j],start,(size_t)(end-start),depth);
            if(!args[j])break;
            start=next;
        }
        if(j==count&&!*start)out=feedback_interpolate(language_values[rule->row][index],args,count);
        for(size_t n=0;n<count;n++)free(args[n]);
        if(out)return out;
    }
    return NULL;
}

char *dc_language_feedback(size_t index,const char *source){
    if(index>=dc_language_count()||!source||!*source||strnlen(source,4097)>4096||strchr(source,'\n'))return NULL;
    return render_feedback(index,source,0);
}

char *dc_language_feedback_block(size_t index,const char *source){
    if(index>=dc_language_count()||!source||!*source)return NULL;
    size_t length=strnlen(source,65537);
    if(length>65536)return NULL;
    char *copy=copy_part(source,length),*result=malloc(length+1);
    if(!copy||!result){free(copy);free(result);return NULL;}
    size_t capacity=length+1,used=0;
    for(char *p=copy;*p;){
        char *end=strchr(p,'\n');
        if(end)*end=0;
        // 先按原文分行再匹配，不递归解释插值后的模型文本和文件名。
        char *localized=dc_language_feedback(index,p);
        const char *line=localized?localized:p;
        size_t n=strlen(line);
        if(n>SIZE_MAX-used-2){free(localized);free(copy);free(result);return NULL;}
        size_t needed=used+n+(end?2:1);
        if(needed>capacity){
            capacity=needed<=SIZE_MAX/2?needed*2:needed;
            char *next=realloc(result,capacity);
            if(!next){free(localized);free(copy);free(result);return NULL;}
            result=next;
        }
        memcpy(result+used,line,n);
        used+=n;
        free(localized);
        if(!end)break;
        result[used++]='\n';
        p=end+1;
    }
    result[used]=0;
    free(copy);
    return result;
}
#endif
