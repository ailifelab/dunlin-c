#ifndef DUNLIN_DESTRUCTIVE_GUARD_H
#define DUNLIN_DESTRUCTIVE_GUARD_H
#include <ctype.h>
#include <string.h>
#include <json-c/json.h>

/* Early admission for explicit destructive commands. This classifier does
 * not replace OS isolation for arbitrary interpreters or compiled programs. */
#ifdef __APPLE__
#include "macos/destructive_guard.inc"
static inline int destructive_request(const char *command,struct json_object *argv) {
    return destructive_workspace_request(command,argv,NULL);
}
#else
typedef struct { int destructive, protected_path, prohibited; } destruction_scan;

static void destruction_word(destruction_scan *scan,char *word) {
    const char *leaf=strrchr(word,'/');
    leaf=leaf?leaf+1:word;
    const char *suffix=strrchr(leaf,'.');
    if(suffix && !strcmp(suffix,".exe")) word[suffix-word]=0;
    const char *utilities[]={"rm","rmdir","rd","del","erase","remove-item","ri","unlink","-delete","chmod","chown","dd"};
    for(size_t i=0;i<sizeof utilities/sizeof *utilities;i++)
        if(!strcmp(leaf,utilities[i]))scan->destructive=1;
    const char *disk[]={"format-volume","clear-disk","diskpart","wipefs","mkfs","newfs","blkdiscard"};
    for(size_t i=0;i<sizeof disk/sizeof *disk;i++)
        if(!strcmp(leaf,disk[i]))scan->prohibited=1;
    if(!strcmp(leaf,"format"))scan->destructive=1;
    if(!strncmp(leaf,"mkfs.",5))scan->prohibited=1;
    const char *path=!strncmp(word,"of=",3)?word+3:word;
    if(isalpha((unsigned char)path[0]) && path[1]==':'){path+=2;if(!*path)scan->protected_path=1;}
    if(!strcmp(path,"/")||!strcmp(path,"/*")||!strcmp(path,"/**")||!strcmp(path,"~")||!strcmp(path,"$home")||!strcmp(path,"$home/*"))scan->protected_path=1;
    const char *roots[]={"/etc","/dev","/system","/usr","/bin","/sbin","/boot","/windows","%systemroot%","$env:systemroot"};
    for(size_t i=0;i<sizeof roots/sizeof *roots;i++) {
        size_t n=strlen(roots[i]);
        if(!strncmp(path,roots[i],n) && (!path[n]||path[n]=='/'))scan->protected_path=1;
    }
}
static void destruction_text(destruction_scan *scan,const char *s) {
    char word[1024];size_t n=0;
    for(;;s++) {
        unsigned char c=(unsigned char)*s;
        if(!c || isspace(c) || strchr(";|&()<>",c)) {
            if(n){word[n]=0;destruction_word(scan,word);n=0;}
            if(!c)break;
        } else if(c!='\'' && c!='"' && n<sizeof word-1) {
            c=c=='\\' ? '/' : (unsigned char)tolower(c);
            if(c!='/' || !n || word[n-1]!='/')word[n++]=(char)c;
        }
    }
}
static int destructive_request(const char *command,struct json_object *argv) {
    destruction_scan scan={0};
    destruction_text(&scan,command);
    if(argv)for(size_t i=0;i<json_object_array_length(argv);i++)
        destruction_text(&scan,json_object_get_string(json_object_array_get_idx(argv,i)));
    return scan.prohibited || (scan.destructive && scan.protected_path);
}
#endif
#endif
