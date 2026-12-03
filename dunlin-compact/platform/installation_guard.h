#ifndef DUNLIN_INSTALLATION_GUARD_H
#define DUNLIN_INSTALLATION_GUARD_H
#include <ctype.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

/* Admission for explicit package-manager installation, not an interpreter
 * sandbox. Recognizing words never authorizes or rewrites a command. */
static int installation_shell(const char *,unsigned);
static int installation_words(const char *,unsigned,const char *const *,size_t,int);
static const char *installation_program(const char *s) {
    const char *p=strrchr(s,'/');return p?p+1:s;
}
static int installation_assignment(const char *s) {
    if(!isalpha((unsigned char)*s)&&*s!='_')return 0;
    while(isalnum((unsigned char)*s)||*s=='_')s++;
    return *s=='=';
}
static int installation_python(const char *s) {
    if(strncmp(s,"python",6))return 0;
    s+=6;
    if(!*s)return 1;
    while(*s){
        if(!isdigit((unsigned char)*s))return 0;
        while(isdigit((unsigned char)*s))s++;
        if(!*s)return 1;
        if(*s++!='.'||!*s)return 0;
    }
    return 0;
}
static int installation_argv(const char *const *argv,size_t count,unsigned depth) {
    if(depth>16)return -1;
    size_t at=0;
    while(at<count){
        if(installation_assignment(argv[at])){at++;continue;}
        const char *p=installation_program(argv[at++]);
        if(!strcmp(p,"env")||!strcmp(p,"sudo")||!strcmp(p,"command")||!strcmp(p,"exec")){
            int env=!strcmp(p,"env"),sudo=!strcmp(p,"sudo");
            while(at<count&&argv[at][0]=='-'){
                const char *flag=argv[at++];
                if(!strcmp(p,"command")&&(!strcmp(flag,"-v")||!strcmp(flag,"-V")))return 0;
                if(!strcmp(flag,"--"))break;
                if(env&&(!strcmp(flag,"-S")||!strcmp(flag,"--split-string")))
                    return at<count?installation_words(argv[at],depth+1,argv+at+1,count-at-1,0):0;
                if(env&&!strncmp(flag,"--split-string=",15))
                    return installation_words(flag+15,depth+1,argv+at,count-at,0);
                if((env&&(!strcmp(flag,"-u")||!strcmp(flag,"--unset")||!strcmp(flag,"-C")||!strcmp(flag,"--chdir")))||
                   (!strcmp(p,"exec")&&!strcmp(flag,"-a"))||
                   (sudo&&(!strcmp(flag,"-u")||!strcmp(flag,"--user")||!strcmp(flag,"-g")||!strcmp(flag,"--group")||
                           !strcmp(flag,"-h")||!strcmp(flag,"--host")||!strcmp(flag,"-p")||!strcmp(flag,"--prompt")||!strcmp(flag,"-C")))){
                    if(at<count)at++;
                }
            }
            continue;
        }
        if(!strcmp(p,"sh")||!strcmp(p,"bash")||!strcmp(p,"zsh")||!strcmp(p,"dash")||!strcmp(p,"ksh")){
            for(;at<count&&argv[at][0]=='-';at++)
                if(argv[at][1]!='-'&&strchr(argv[at]+1,'c')&&at+1<count)
                    return installation_shell(argv[at+1],depth+1);
            return 0;
        }
        if(installation_python(p)){
            for(;at<count;at++){
                if(!strcmp(argv[at],"-m")&&at+1<count&&
                   (!strcmp(argv[at+1],"pip")||!strcmp(argv[at+1],"pip3"))){at+=2;p="pip";break;}
                if(argv[at][0]!='-')return 0;
                if(!strcmp(argv[at],"-c"))return 0;
            }
        }
        if(strcmp(p,"brew")&&strcmp(p,"apt")&&strcmp(p,"apt-get")&&strcmp(p,"pip")&&strcmp(p,"pip3"))return 0;
        for(;at<count;at++){
            const char *v=argv[at];
            if(!strcmp(v,"-o")||!strcmp(v,"--option")||!strcmp(v,"-c")||!strcmp(v,"--config-file")||
               !strcmp(v,"--cache-dir")||!strcmp(v,"--log")||!strcmp(v,"--proxy")){
                if(at+1<count)at++;
                continue;
            }
            if(v[0]=='-')continue;
            return !strcmp(v,"install");
        }
        return 0;
    }
    return 0;
}
/* Quote-aware command boundaries also cover pipes, OR and newlines. Redirect
 * operands are data; echo/printf arguments containing install text stay data.
 * Expansion and arbitrary code remain subject to the normal execution policy. */
static int installation_words(const char *source,unsigned depth,const char *const *tail,size_t tails,int shell) {
    if(!source)return 0;
    if(depth>16)return -1;
    size_t length=strlen(source);
    if(tails>SIZE_MAX-length-1)return -1;
    size_t capacity=length+tails+1;
    if(capacity>SIZE_MAX/sizeof(const char *))return -1;
    char *copy=malloc(length+1);
    const char **argv=malloc(capacity*sizeof *argv);
    if(!copy||!argv){free(copy);free(argv);return -1;}
    size_t count=0;
    char *out=copy,*word=NULL,quote=0;
    int redirect=0,result=0,quoted_word=0;
    for(const char *s=source;;s++){
        char ch=*s;
        int boundary=shell&&!quote&&ch&&strchr(";|&()\n\r",ch);
        int redirection=shell&&!quote&&(ch=='<'||ch=='>'||(ch=='&'&&s[1]=='>'));
        if(!ch||(!quote&&isspace((unsigned char)ch))||boundary||redirection){
            if(word){
                *out++=0;
                int fd=redirection&&!quoted_word&&*word&&strspn(word,"0123456789")==strlen(word);
                if(!redirect&&!fd){
                    if(count==capacity){result=-1;break;}
                    argv[count++]=word;
                }
                word=NULL;redirect=0;quoted_word=0;
            }
            if(redirection){
                if(ch=='&')s++;
                while(s[1]=='<'||s[1]=='>')s++;
                if(s[1]=='&')s++;
                redirect=1;continue;
            }
            if(!ch||boundary){
                if(!ch){
                    if(tails>capacity-count){result=-1;break;}
                    for(size_t i=0;i<tails;i++)argv[count++]=tail[i];
                }
                result=installation_argv(argv,count,depth);
                if(result||!ch)break;
                count=0;out=copy;redirect=0;
            }
            continue;
        }
        if(!quote&&ch=='#'&&!word){
            while(s[1]&&s[1]!='\n')s++;
            continue;
        }
        if(!word)word=out;
        if(ch=='\\'&&quote!='\''&&s[1]){
            quoted_word=1;
            char next=s[1];
            if(quote=='"'&&next!='"'&&next!='\\'&&next!='$'&&next!='`'&&next!='\n')*out++=ch;
            else {s++;if(next!='\n')*out++=next;}
        }else if((ch=='\''||ch=='"')&&(!quote||quote==ch)){quoted_word=1;quote=quote?0:ch;}
        else *out++=ch;
    }
    free(argv);free(copy);return result;
}
static int installation_shell(const char *source,unsigned depth) {
    return installation_words(source,depth,NULL,0,1);
}
#endif
