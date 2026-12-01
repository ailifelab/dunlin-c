#ifndef DUNLIN_XCODE_COMMAND_H
#define DUNLIN_XCODE_COMMAND_H
#include "xcode_arguments.h"
#include <stddef.h>
#include <string.h>

/* Only literal words, an optional trailing stdout redirect and a successful
 * build's optional product invocation. Return 1 when parsed, -1 for a recognized
 * Xcode command with unsupported syntax, and 0 for other commands. All
 * pointers borrow storage inside the parsed object. */
typedef struct {
    char words[8193];
    char *argv[66]; /* Includes argv[0]; at most 64 additional words. */
    size_t argc;
    char *output;
    int stderr_to_stdout;
    char *product;
} xcode_shell;

static const char *xcode_skip_space(const char *p) {
    while(*p==' ' || *p=='\t')p++;
    return p;
}

static int xcode_literal_byte(unsigned char c) {
    return c>=128 || (c>='a' && c<='z') || (c>='A' && c<='Z') ||
           (c>='0' && c<='9') || (c && strchr("_+./=:@,%-",c)!=NULL);
}

/* Decode a single literal shell word. Special shell characters are either
 * delimiters or rejected unless a quote or escape makes them literal. */
static int xcode_literal_word(const char **input,char **storage,char *end) {
    const char *p=*input,*start=p;
    char *dst=*storage,quote=0;
    while(*p){
        unsigned char c=(unsigned char)*p;
        if(!quote && strchr(" \t\n<>()|;&",c))break;
        if(c<32 || c==127 || dst==end)return 0;
        if(quote && c==(unsigned char)quote){quote=0;p++;continue;}
        if(!quote && (c=='\'' || c=='"')){quote=(char)c;p++;continue;}
        if(c=='\\' && quote!='\''){
            unsigned char next=(unsigned char)p[1];
            if(next<32 || next==127)return 0;
            if(!quote || strchr("\\`$\"",next))p++;
            *dst++=*p++;
            continue;
        }
        if(quote=='"' && (c=='$' || c=='`'))return 0;
        if(!quote && !xcode_literal_byte(c))return 0;
        *dst++=*p++;
    }
    if(quote || p==start || dst==end)return 0;
    *dst++=0;
    *storage=dst;
    *input=p;
    return 1;
}

static int xcode_shell_parse(const char *command,xcode_shell *parsed) {
    if(!command || !parsed)return 0;
    *parsed=(xcode_shell){0};
    const char *p=xcode_skip_space(command);
    char *dst=parsed->words,*end=dst+sizeof parsed->words;
    if(!xcode_literal_word(&p,&dst,end) ||
       (strcmp(parsed->words,"xcodebuild") && strcmp(parsed->words,"/usr/bin/xcodebuild")))return 0;
    parsed->argv[parsed->argc++]=parsed->words;
    p=xcode_skip_space(p);
    while(*p && *p!='>' && *p!='&'){
        char *word=dst;
        if(parsed->argc>=65 || !xcode_literal_word(&p,&dst,end))return -1;
        /* Digit-only words touching '>' may identify a descriptor, not an
         * Xcode argument. Leave unsupported redirects out of this grammar. */
        if(*p=='>' && *word && !word[strspn(word,"0123456789")])return -1;
        parsed->argv[parsed->argc++]=word;
        p=xcode_skip_space(p);
    }
    if(*p=='>'){
        p=xcode_skip_space(p+1);
        parsed->output=dst;
        if(!xcode_literal_word(&p,&dst,end) || !xcode_relative_file(parsed->output))return -1;
        p=xcode_skip_space(p);
        if(!strncmp(p,"2>&1",4)){
            parsed->stderr_to_stdout=1;
            p=xcode_skip_space(p+4);
        }
    }
    if(!strncmp(p,"&&",2)){
        p=xcode_skip_space(p+2);
        parsed->product=dst;
        if(!xcode_literal_word(&p,&dst,end) || !strchr(parsed->product,'/') ||
           !xcode_relative_file(parsed->product))return -1;
        p=xcode_skip_space(p);
    }
    return *p?-1:1;
}
#endif
