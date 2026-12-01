#include "dunlin/persistent_shell.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    NONCE_BYTES=16, NONCE_CHARS=2*NONCE_BYTES,
    PREFIX_SIZE=NONCE_CHARS+2, START_SIZE=PREFIX_SIZE+2, END_SIZE=PREFIX_SIZE+5
};
enum { START, OUTPUT, DONE, BAD };
struct dl_shell_session {
    dl_shell_transport_v1 transport;
    atomic_bool busy;
    int unavailable;
};
typedef struct {
    unsigned char start[START_SIZE],prefix[PREFIX_SIZE],candidate[END_SIZE];
    size_t matched,capacity;
    dl_shell_result *result;
    int phase;
} observation;

static int enter(dl_shell_session *session)
{
    bool free=false;
    return atomic_compare_exchange_strong(&session->busy,&free,true);
}

static int reset_locked(dl_shell_session *session)
{
    session->unavailable=!session->transport.reset(session->transport.user);
    return !session->unavailable;
}

dl_shell_session *dl_shell_session_open(const dl_shell_transport_v1 *transport)
{
    if(!transport||!transport->entropy||!transport->exchange||!transport->reset)return NULL;
    dl_shell_session *session=calloc(1,sizeof *session);
    if(!session)return NULL;
    session->transport=*transport;
    atomic_init(&session->busy,false);
    return session;
}

int dl_shell_session_reset(dl_shell_session *session)
{
    if(!session||!enter(session))return 0;
    int reset=reset_locked(session);
    atomic_store(&session->busy,false);
    return reset;
}

int dl_shell_session_close(dl_shell_session *session)
{
    if(!session)return 1;
    if(!dl_shell_session_reset(session))return 0;
    free(session);
    return 1;
}

void dl_shell_result_clear(dl_shell_result *result)
{
    if(result){
        free(result->output);
        *result=(dl_shell_result){.exit_code=-1};
    }
}

static char *script_for(const char *command,size_t length,const char *nonce,size_t *size)
{
    /* Redirection prevents the evaluated command from consuming scripts
     * queued on Bash's control input. It does not change the interpreter's
     * variables, functions, options or working directory. */
    static const char begin[]="builtin printf '\\036%s:S\\037' '%s'; builtin eval -- '";
    static const char end[]="' </dev/null; builtin printf '\\036%s:E%%03d\\037' '%s' \"$?\"\n";
    size_t capacity=length*4+sizeof begin+sizeof end+128;
    char *script=malloc(capacity);
    if(!script)return NULL;
    char *at=script+snprintf(script,capacity,begin,"%s",nonce);
    for(size_t i=0;i<length;i++){
        if(command[i]=='\''){
            memcpy(at,"'\\''",4);
            at+=4;
        }else *at++=command[i];
    }
    int final=snprintf(at,capacity-(size_t)(at-script),end,"%s",nonce);
    *size=(size_t)(at-script)+(size_t)final;
    return script;
}

static void collect(observation *o,const unsigned char *bytes,size_t n)
{
    size_t count=o->capacity-o->result->length;
    if(count>n)count=n;
    if(count)memcpy(o->result->output+o->result->length,bytes,count);
    o->result->length+=count;
    if(count<n)o->result->truncated=1;
}

static int matches(const observation *o,unsigned char value)
{
    size_t at=o->matched;
    if(at<PREFIX_SIZE)return value==o->prefix[at];
    if(at==PREFIX_SIZE)return value=='E';
    if(at==END_SIZE-1)return value==31;
    return value>='0'&&value<='9';
}

static int receive(void *user,const void *bytes,size_t length)
{
    observation *o=user;
    const unsigned char *wire=bytes;
    for(size_t i=0;i<length;i++){
        unsigned char value=wire[i];
        if(o->phase==START){
            if(value!=o->start[o->matched]){
                o->phase=BAD;
                return 0;
            }
            if(++o->matched==START_SIZE){o->phase=OUTPUT;o->matched=0;}
            continue;
        }
        if(o->phase!=OUTPUT){o->phase=BAD;return 0;}
        if(!matches(o,value)){
            collect(o,o->candidate,o->matched);
            o->matched=0;
            if(value!=o->prefix[0]){collect(o,&value,1);continue;}
        }
        o->candidate[o->matched++]=value;
        if(o->matched==END_SIZE){
            const unsigned char *digits=o->candidate+PREFIX_SIZE+1;
            int code=(digits[0]-'0')*100+(digits[1]-'0')*10+digits[2]-'0';
            if(code>255||i+1!=length){o->phase=BAD;return 0;}
            o->result->exit_code=code;
            o->matched=0;
            o->phase=DONE;
            return 0;
        }
    }
    return 1;
}

static dl_shell_status outcome(dl_shell_wire_status status,const observation *observed,int exit_code)
{
    dl_shell_result *result=observed->result;
    if(status==DL_SHELL_WIRE_RECEIVED&&observed->phase==DONE)return DL_SHELL_COMPLETED;
    result->exit_code=-1;
    if(observed->phase==BAD)return DL_SHELL_UNKNOWN;
    /* Even a partial start frame contradicts a claim that no script was sent. */
    if((observed->phase!=START||observed->matched) &&
       (status==DL_SHELL_WIRE_REFUSED||status==DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH||
        status==DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH))return DL_SHELL_UNKNOWN;
    switch(status){
    case DL_SHELL_WIRE_EXITED:
        if(exit_code<0||exit_code>255)return DL_SHELL_UNKNOWN;
        result->exit_code=exit_code;
        return DL_SHELL_EXITED;
    case DL_SHELL_WIRE_TIMEOUT: return DL_SHELL_TIMEOUT;
    case DL_SHELL_WIRE_CANCELLED: return DL_SHELL_CANCELLED;
    case DL_SHELL_WIRE_REFUSED: return DL_SHELL_UNAVAILABLE;
    case DL_SHELL_WIRE_TIMEOUT_BEFORE_DISPATCH: return DL_SHELL_TIMEOUT_BEFORE_DISPATCH;
    case DL_SHELL_WIRE_CANCELLED_BEFORE_DISPATCH: return DL_SHELL_CANCELLED_BEFORE_DISPATCH;
    default: return DL_SHELL_UNKNOWN;
    }
}

dl_shell_status dl_shell_session_run(dl_shell_session *session,const char *command,size_t length,
    unsigned timeout_ms,size_t limit,dl_shell_cancelled cancelled,void *cancel_user,
    dl_shell_result *result)
{
    if(!result)return DL_SHELL_INVALID;
    *result=(dl_shell_result){.exit_code=-1};
    if(!session||!command||!length||length>32768||memchr(command,0,length)||
       !timeout_ms||limit>1048576)return DL_SHELL_INVALID;
    if(!enter(session))return DL_SHELL_BUSY;
    dl_shell_status status=DL_SHELL_UNAVAILABLE;
    if(session->unavailable)goto done;
    if(cancelled&&cancelled(cancel_user)){status=DL_SHELL_CANCELLED_BEFORE_DISPATCH;goto done;}
    unsigned char random[NONCE_BYTES];
    if(!session->transport.entropy(session->transport.user,random,sizeof random))goto done;
    static const char hex[]="0123456789abcdef";
    char nonce[NONCE_CHARS+1];
    for(size_t i=0;i<sizeof random;i++){
        nonce[i*2]=hex[random[i]>>4];
        nonce[i*2+1]=hex[random[i]&15];
    }
    nonce[sizeof nonce-1]=0;
    size_t length_on_wire=0;
    char *script=script_for(command,length,nonce,&length_on_wire);
    if(!script)goto done;
    if(limit&&!(result->output=malloc(limit))){free(script);goto done;}
    observation o={.capacity=limit,.result=result};
    o.prefix[0]=30;
    memcpy(o.prefix+1,nonce,sizeof nonce-1);
    o.prefix[PREFIX_SIZE-1]=':';
    memcpy(o.start,o.prefix,sizeof o.prefix);
    o.start[PREFIX_SIZE]='S';
    o.start[START_SIZE-1]=31;
    int exit_code=-1;
    dl_shell_wire_status wire=session->transport.exchange(session->transport.user,script,
        length_on_wire,timeout_ms,cancelled,cancel_user,receive,&o,&exit_code);
    free(script);
    if(o.phase==OUTPUT)collect(&o,o.candidate,o.matched);
    status=outcome(wire,&o,exit_code);
    if(status!=DL_SHELL_COMPLETED&&status!=DL_SHELL_TIMEOUT_BEFORE_DISPATCH&&
       status!=DL_SHELL_CANCELLED_BEFORE_DISPATCH)result->reset=reset_locked(session);
done:
    atomic_store(&session->busy,false);
    return status;
}
