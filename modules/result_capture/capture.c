/* Bounded capture state machine. Storage operations are in storage_macos.c. */
#define _DARWIN_C_SOURCE 1
#include "capture_internal.h"
#include <dunlin/content_hash.h>
#include <json-c/json.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
static int dl_result_capture_hex(const char *s) {
    return s&&strnlen(s,65)==64&&strspn(s,"0123456789abcdef")==64;
}
static int dl_result_capture_owner(dl_result_capture *c) { return c&&pthread_equal(c->coordinator,pthread_self())&&c->options.host.is_coordinator(c->options.host.user); }
static J *dl_result_capture_field(const J *o,const char *key) {
    J *v=NULL;if(json_object_is_type(o,json_type_object))json_object_object_get_ex((J *)o,key,&v);return v;
}
static int dl_result_capture_string(const J *o,const char *key,const char *expected) {
    J *v=dl_result_capture_field(o,key);return json_object_is_type(v,json_type_string)&&
        (size_t)json_object_get_string_len(v)==strlen(expected)&&!strcmp(json_object_get_string(v),expected);
}


static void dl_result_capture_u64(unsigned char *p,uint64_t x) { for(unsigned i=0;i<8;i++){p[i]=(unsigned char)x;x>>=8;} }
static uint64_t dl_result_capture_get64(const unsigned char *p) { uint64_t x=0;for(unsigned i=0;i<8;i++)x|=(uint64_t)p[i]<<(8*i);return x; }
static void dl_result_capture_hash_field(unsigned char *p,const char s[65]) { memcpy(p,s,64); }

/* Dual fixed metadata pages: write alternate checksum/revision, then fullsync.
 * They are crash-detectable, not a claim that filesystem sectors are atomic. */
static int dl_result_capture_metadata(dl_result_capture_ticket *t) {
    unsigned char b[DL_RESULT_CAPTURE_PAGE]={0};dl_result_capture_cold_record *r=&t->disk;char digest[65];
    memcpy(b,"DCRAW02",7);dl_result_capture_u64(b+8,++r->revision);dl_result_capture_u64(b+16,r->phase);
    dl_result_capture_u64(b+24,(uint64_t)r->raw_status);dl_result_capture_u64(b+32,r->raw_bytes);
    dl_result_capture_u64(b+40,r->raw_bound);dl_result_capture_u64(b+48,r->pair_bound);dl_result_capture_u64(b+64,r->flags);
    dl_result_capture_u64(b+72,r->source_sequence);dl_result_capture_u64(b+80,r->proposal_sequence);dl_result_capture_u64(b+88,r->source_transaction);dl_result_capture_u64(b+96,r->observed_transaction);
    dl_result_capture_u64(b+104,r->authority);dl_result_capture_u64(b+112,r->parallel_attempt);dl_result_capture_u64(b+120,r->pending_transaction);
    const char *fields[]={r->key,r->scope,r->run,r->principal,r->route,r->call_hash,
        r->args_hash,r->raw_hash,r->loop_pair_hash,r->canonical_pair_hash,r->next_descriptor,r->session_hash,r->name_hash,r->operation_hash,r->pending_source_hash};
    for(size_t i=0;i<sizeof fields/sizeof *fields;i++)dl_result_capture_hash_field(b+128+64*i,fields[i]);
    dc_sha256(b,sizeof b,digest);memcpy(b+DL_RESULT_CAPTURE_PAGE-64,digest,64);
    off_t offset=(r->revision&1)?0:DL_RESULT_CAPTURE_PAGE;
    return t->fd>=0&&dl_result_capture_write(t->fd,b,sizeof b,offset)&&dl_result_capture_fullsync(t->fd);
}
static ah_status dl_result_capture_stop(dl_result_capture *c) { return c->options.host.stop(c->options.host.user); }

static dl_result_capture_ticket *dl_result_capture_find(dl_result_capture *c,const char key[65]) {
    for(unsigned i=0;i<DL_RESULT_CAPTURE_MAX_LIVE;i++)if(c->live[i]&&!strcmp(c->live[i]->disk.key,key))return c->live[i];return NULL;
}
static int dl_result_capture_hash_text(const char *s,size_t limit,char digest[65]) {
    if(!s)return 0;size_t n=strnlen(s,limit+1);if(n>limit)return 0;dc_sha256(s,n,digest);return 1;
}
/* Universal serialized FINAL paired-row bound, not raw bytes/Loop output cap.
 * A valid tool witness containing aggregate_bound ASCII bytes has serialized
 * size >= every outstanding pair + delimiters. The actual Loop evaluator then
 * checks its own max_message/context/schema view. Aggregating into ONE witness
 * is conservative: it may reject a batch whose individual rows could fit.
 * Explicit count arithmetic also covers the evaluator's one-message shape. */
static ah_status dl_result_capture_loop_bound(dl_result_capture *c,const ah_tool_reservation_view_v1 *v,
        dl_result_capture_ticket *current,size_t bound) {
    if(!v->evaluate||!v->paired_envelope||!bound||bound>DL_RESULT_CAPTURE_MAX_RAW)return AH_DENIED;
    size_t sum=bound,count=1;
    for(unsigned i=0;i<DL_RESULT_CAPTURE_MAX_LIVE;i++) {
        dl_result_capture_ticket *t=c->live[i];
        if(!t||t==current||t->acked||!t->disk.pair_bound)continue;
        if(t->disk.pair_bound>DL_RESULT_CAPTURE_MAX_RAW-sum)return AH_BUDGET;
        sum+=(size_t)t->disk.pair_bound;count++;
    }
    if(count>v->limits.max_messages||v->history_messages>v->limits.max_messages-count||
       count>(DL_RESULT_CAPTURE_MAX_RAW-sum)/2)return AH_BUDGET;
    sum+=2*count; /* Dominate new JSON-array separators, even empty history. */
    char *text=malloc(sum+1);if(!text)return AH_FAILED;memset(text,'x',sum);text[sum]=0;
    J *candidate=NULL;
    if(json_object_deep_copy((J *)v->paired_envelope,&candidate,NULL)||!candidate){free(text);return AH_FAILED;}
    J *content=json_object_new_string_len(text,(int)sum);free(text);
    if(!content||json_object_object_add(candidate,"content",content)) {
        json_object_put(content);json_object_put(candidate);return AH_FAILED;
    }
    const char *encoded=json_object_to_json_string_ext(candidate,JSON_C_TO_STRING_PLAIN);
    if(!encoded||strlen(encoded)<sum){json_object_put(candidate);return AH_FAILED;}
    ah_status status=v->evaluate(v->evaluation_context,candidate);json_object_put(candidate);
    return status==AH_DONE?AH_DONE:status==AH_BUDGET?AH_BUDGET:AH_FAILED;
}
static ah_status dl_result_capture_prepare(void *user,const ah_tool_reservation_view_v1 *v,void **out,char *error,size_t cap) {
    dl_result_capture *c=user;*out=NULL;
    if(cap)snprintf(error,cap,"bounded durable capture unavailable");
    if(!dl_result_capture_owner(c)||c->admission_closed||!v||!v->proposal_sequence_known)return AH_FAILED;
    ah_status stopped=dl_result_capture_stop(c);if(stopped!=AH_DONE)return stopped;
    unsigned index=0;while(index<DL_RESULT_CAPTURE_MAX_LIVE&&c->live[index])index++;if(index==DL_RESULT_CAPTURE_MAX_LIVE)return AH_BUDGET;
    dl_result_capture_ticket *t=calloc(1,sizeof *t);if(!t)return AH_FAILED;t->owner=c;t->fd=-1;
    c->live[index]=t;*out=t; /* Every failure below has exactly one cleanup ticket. */
    dl_result_capture_cold_record *r=&t->disk;r->phase=DL_RESULT_CAPTURE_READY;r->proposal_sequence=v->proposal_sequence;
    if(!v->call_id||strnlen(v->call_id,257)>256)return AH_FAILED;
    memcpy(t->call,v->call_id,strlen(v->call_id)+1);
    char session[65],name[65];
    if(!dl_result_capture_hash_text(v->session_id,256,session)||!dl_result_capture_hash_text(v->call_id,256,r->call_hash)||
       !dl_result_capture_hash_text(v->name,128,name)||!dl_result_capture_hash_text(v->exact_arguments,1024*1024,r->args_hash))return AH_FAILED;
    dl_result_capture_route_bound bound={0};
    ah_status rc=c->options.host.route_acquire(c->options.host.user,v,&bound);t->route_hold=bound.hold;
    if(rc!=AH_DONE)return rc;
    if(!bound.hold||!bound.complete_enforced||!bound.text_only_no_external_artifacts||!dl_result_capture_hex(bound.generation)||!bound.raw_bytes||
        bound.raw_bytes>DL_RESULT_CAPTURE_MAX_RAW||!bound.paired_json_bytes||bound.paired_json_bytes>DL_RESULT_CAPTURE_MAX_RAW)return AH_DENIED;
    /* Limits only provide an additional rejection: never synthesize a complete
     * route bound from limits.max_output_bytes or the selected byte evaluator. */
    if(v->effect&&!bound.pending_operation_enforced)return AH_DENIED;
    if(bound.raw_bytes>v->limits.max_output_bytes)return AH_BUDGET;
    r->raw_bound=bound.raw_bytes;r->pair_bound=bound.paired_json_bytes;
    r->authority=(v->approval?1u:0u)|(v->effect?2u:0u);r->parallel_attempt=v->parallel_attempt;
    memcpy(r->session_hash,session,65);memcpy(r->name_hash,name,65);
    memcpy(r->scope,c->options.scope,65);memcpy(r->run,c->options.run,65);memcpy(r->principal,c->options.principal,65);memcpy(r->route,bound.generation,65);
    char framed[1024];int n=snprintf(framed,sizeof framed,"v1:%s:%s:%s:%s:%s:%s:%s:%s:%zu:%u:%d:%d",r->scope,r->run,r->principal,r->route,session,r->call_hash,name,r->args_hash,v->proposal_sequence,v->parallel_attempt,v->approval,v->effect);
    if(n<0||(size_t)n>=sizeof framed)return AH_FAILED;dc_sha256(framed,(size_t)n,r->key);
    rc=c->options.host.next_request_acquire(c->options.host.user,v,&bound,r->key,&t->next_hold,r->next_descriptor);
    if(rc!=AH_DONE)return rc;if(!t->next_hold||!dl_result_capture_hex(r->next_descriptor))return AH_DENIED;
    rc=dl_result_capture_loop_bound(c,v,t,bound.paired_json_bytes);if(rc!=AH_DONE)return rc;
    uint64_t bytes=(DL_RESULT_CAPTURE_DATA_OFFSET+r->raw_bound+4095)&~UINT64_C(4095);
    if(!dl_result_capture_quota(c,bytes))return AH_BUDGET;
    char filename[80];snprintf(filename,sizeof filename,"cap-%s",r->key);
    t->fd=dl_result_capture_storage_create(c,filename);
    if(t->fd<0)return errno==EEXIST?AH_DENIED:AH_FAILED; /* Never replay same key. */
    if(!dl_result_capture_private(t->fd,0)||!dl_result_capture_allocate(t->fd,bytes)||!dl_result_capture_quota(c,0)||!dl_result_capture_metadata(t)||!dl_result_capture_storage_syncroot(c))return AH_FAILED;
    stopped=dl_result_capture_stop(c);return stopped; /* Check cancellation AFTER physical I/O. */
}
static void dl_result_capture_returned(void *user,void *opaque,const ah_tool_reservation_return_v1 *v) {
    dl_result_capture *c=user;dl_result_capture_ticket *t=opaque;
    if(!dl_result_capture_owner(c)||!t||t->owner!=c||t->returned){if(c)c->admission_closed=1;return;}
    t->returned=1;t->disk.raw_status=v->status;
    size_t n=v->output?strnlen(v->output,(size_t)t->disk.raw_bound+1):0;
    if(!v->output)t->disk.flags|=DL_RESULT_CAPTURE_NULL;
    if(n>t->disk.raw_bound||t->fd<0||
       !dl_result_capture_write(t->fd,v->output,n,DL_RESULT_CAPTURE_DATA_OFFSET)||!dl_result_capture_fullsync(t->fd)) {
        t->capture_failed=1;t->disk.flags|=DL_RESULT_CAPTURE_CAPTURE_FAILED;t->disk.phase=DL_RESULT_CAPTURE_QUARANTINE;
    } else {
        dc_sha256(v->output,n,t->disk.raw_hash);t->disk.raw_bytes=n;
        t->disk.flags|=DL_RESULT_CAPTURE_HAS_RAW;t->disk.phase=DL_RESULT_CAPTURE_RETURNED;
    }
    if(!dl_result_capture_metadata(t)){t->capture_failed=1;t->disk.flags|=DL_RESULT_CAPTURE_CAPTURE_FAILED;}
    /* No broad reject-next-save switch: save_check matches THIS ticket/pair. */
}
static int dl_result_capture_pair_hash(const J *pair,size_t cap,char hash[65]) {
    const char *s=json_object_to_json_string_ext((J *)pair,JSON_C_TO_STRING_PLAIN);
    if(!s)return 0;size_t n=strnlen(s,cap+1);if(n>cap)return 0;dc_sha256(s,n,hash);return 1;
}
static int dl_result_capture_pair(dl_result_capture_ticket *t,const dl_result_capture_source_pair *p,char loop[65],char canonical[65]) {
    return p->proposal_sequence==t->disk.proposal_sequence&&
        dl_result_capture_string(p->loop_pair,"role","tool")&&dl_result_capture_string(p->loop_pair,"tool_call_id",t->call)&&
        dl_result_capture_string(p->canonical_pair,"role","tool")&&dl_result_capture_string(p->canonical_pair,"tool_call_id",t->call)&&
        dl_result_capture_pair_hash(p->loop_pair,(size_t)t->disk.pair_bound,loop)&&
        dl_result_capture_pair_hash(p->canonical_pair,(size_t)t->disk.pair_bound,canonical);
}
static int dl_result_capture_candidate(dl_result_capture *c,uint64_t tx,const dl_result_capture_source_pair *pairs,size_t n,dl_result_capture_batch *out) {
    if(!tx||n>DL_RESULT_CAPTURE_MAX_LIVE||(n&&!pairs))return 0;
    memset(out,0,sizeof *out);out->active=n!=0;out->transaction=tx;out->count=n;
    for(size_t i=0;i<n;i++) {
        if(!dl_result_capture_hex(pairs[i].key)||pairs[i].transaction!=tx)return 0;
        for(size_t j=0;j<i;j++)if(!strcmp(pairs[i].key,pairs[j].key))return 0;
        dl_result_capture_ticket *t=dl_result_capture_find(c,pairs[i].key);dl_result_capture_member *m=&out->members[i];
        if(!t||!t->returned||t->capture_failed||t->reconcile_failed||
            ((t->disk.authority&2)&&!t->pending_bound)||
            !dl_result_capture_pair(t,&pairs[i],m->loop,m->canonical))return 0;
        memcpy(m->key,pairs[i].key,65);memcpy(m->raw,t->disk.raw_hash,65);
        m->proposal=pairs[i].proposal_sequence;m->sequence=pairs[i].source_sequence;
    }return 1;
}
static int dl_result_capture_same_batch(const dl_result_capture_batch *a,const dl_result_capture_batch *b) {
    if(a->transaction!=b->transaction||a->count!=b->count)return 0;
    for(size_t i=0;i<a->count;i++) {
        const dl_result_capture_member *x=&a->members[i],*y=&b->members[i];
        if(strcmp(x->key,y->key)||strcmp(x->loop,y->loop)||strcmp(x->canonical,y->canonical)||
            strcmp(x->raw,y->raw)||x->proposal!=y->proposal||x->sequence!=y->sequence)return 0;
    }return 1;
}
ah_status dl_result_capture_save_check(dl_result_capture *c,uint64_t transaction,const dl_result_capture_source_pair *pairs,size_t n) {
    if(!dl_result_capture_owner(c))return AH_FAILED;dl_result_capture_batch candidate;
    if(!dl_result_capture_candidate(c,transaction,pairs,n,&candidate))return AH_FAILED;
    if(c->batch.active) {
        if(!n&&transaction!=c->batch.transaction)return AH_DONE;
        return dl_result_capture_same_batch(&c->batch,&candidate)?AH_DONE:AH_FAILED;
    }
    if(n)c->batch=candidate;
    return AH_DONE;
}
int dl_result_capture_save_abort(dl_result_capture *c,uint64_t transaction) {
    if(!dl_result_capture_owner(c)||!transaction)return 0;
    if(!c->batch.active)return 1;
    if(c->batch.transaction!=transaction)return 0;
    memset(&c->batch,0,sizeof c->batch);return 1;
}
static int dl_result_capture_postcommit_error(dl_result_capture *c,uint64_t tx,const dl_result_capture_source_pair *pairs,size_t n) {
    c->admission_closed=1;
    for(unsigned i=0;i<DL_RESULT_CAPTURE_MAX_LIVE;i++) {
        dl_result_capture_ticket *t=c->live[i];if(!t)continue;int affected=0;
        if(c->batch.active&&c->batch.transaction==tx)
            for(size_t j=0;j<c->batch.count;j++)affected|=!strcmp(t->disk.key,c->batch.members[j].key);
        if(pairs&&n<=DL_RESULT_CAPTURE_MAX_LIVE)
            for(size_t j=0;j<n;j++)if(dl_result_capture_hex(pairs[j].key))affected|=!strcmp(t->disk.key,pairs[j].key);
        if(!affected)continue;
        t->reconcile_failed=1;t->disk.phase=DL_RESULT_CAPTURE_QUARANTINE;
        t->disk.flags|=DL_RESULT_CAPTURE_RECONCILE_FAILED|DL_RESULT_CAPTURE_COMMIT_OBSERVED;t->disk.observed_transaction=tx;
        (void)dl_result_capture_metadata(t); /* Failure cannot erase real source COMMIT truth. */
    }
    if(c->batch.active&&c->batch.transaction==tx)memset(&c->batch,0,sizeof c->batch);
    return 0;
}
/* Bind only actual new rows to their still-live ticket/proposal. No blanket
 * next-save latch and no model-supplied ticket key. Unsupported remapping of
 * source rows fails closed instead of assuming sequence equivalence. */
ah_status dl_result_capture_save_collect(dl_result_capture *c,const J *loop_state,const J *canonical_state,
        size_t before,uint64_t transaction,dl_result_capture_source_pair pairs[DL_RESULT_CAPTURE_MAX_LIVE],size_t *count) {
    if(!dl_result_capture_owner(c)||!pairs||!count||!transaction)return AH_FAILED;*count=0;
    J *loop=dl_result_capture_field(loop_state,"messages"),*canonical=dl_result_capture_field(canonical_state,"messages");
    if(!json_object_is_type(loop,json_type_array)||!json_object_is_type(canonical,json_type_array)||
        json_object_array_length(loop)!=json_object_array_length(canonical)||before>json_object_array_length(loop))return AH_FAILED;
    for(size_t i=before;i<json_object_array_length(loop);i++) {
        J *row=json_object_array_get_idx(loop,i);
        if(!dl_result_capture_string(row,"role","tool"))continue;
        dl_result_capture_ticket *found=NULL;
        for(unsigned j=0;j<DL_RESULT_CAPTURE_MAX_LIVE;j++) {
            dl_result_capture_ticket *t=c->live[j];
            if(t&&t->returned&&dl_result_capture_string(row,"tool_call_id",t->call)) {
                if(found||t->disk.proposal_sequence>=i)return AH_FAILED;found=t;
            }
        }
        if(!found)continue; /* e.g. known-unexecuted diagnostic, no raw body. */
        J *proposal=json_object_array_get_idx(loop,(size_t)found->disk.proposal_sequence);
        J *calls=dl_result_capture_field(proposal,"tool_calls");unsigned matched=0;
        if(!json_object_is_type(calls,json_type_array))return AH_FAILED;
        for(size_t j=0;j<json_object_array_length(calls);j++)
            matched+=dl_result_capture_string(json_object_array_get_idx(calls,j),"id",found->call);
        if(matched!=1||*count==DL_RESULT_CAPTURE_MAX_LIVE)return AH_FAILED;
        dl_result_capture_source_pair *p=&pairs[(*count)++];memset(p,0,sizeof *p);
        memcpy(p->key,found->disk.key,65);p->proposal_sequence=found->disk.proposal_sequence;
        p->source_sequence=i;p->transaction=transaction;p->loop_pair=row;p->canonical_pair=json_object_array_get_idx(canonical,i);
    }
    return dl_result_capture_save_check(c,transaction,pairs,*count);
}
int dl_result_capture_save_ack(dl_result_capture *c,uint64_t transaction,const dl_result_capture_source_pair *pairs,size_t n,int success) {
    if(!dl_result_capture_owner(c))return 0;
    if(!success)return dl_result_capture_save_abort(c,transaction);
    dl_result_capture_batch candidate;
    if(!dl_result_capture_candidate(c,transaction,pairs,n,&candidate))return dl_result_capture_postcommit_error(c,transaction,pairs,n);
    if(!n&&(!c->batch.active||transaction!=c->batch.transaction))return 1;
    if(!c->batch.active||!dl_result_capture_same_batch(&c->batch,&candidate))return dl_result_capture_postcommit_error(c,transaction,pairs,n);
    /* Validate the COMPLETE immutable batch before changing ANY member. */
    for(size_t i=0;i<n;i++) {
        dl_result_capture_ticket *t=dl_result_capture_find(c,candidate.members[i].key);const dl_result_capture_member *m=&candidate.members[i];
        t->acked=1;t->disk.flags|=DL_RESULT_CAPTURE_SOURCE_ACK|DL_RESULT_CAPTURE_COMMIT_OBSERVED;
        t->disk.source_sequence=m->sequence;t->disk.source_transaction=transaction;t->disk.observed_transaction=transaction;
        memcpy(t->disk.loop_pair_hash,m->loop,65);memcpy(t->disk.canonical_pair_hash,m->canonical,65);
    }
    for(size_t i=0;i<n;i++)if(!dl_result_capture_metadata(dl_result_capture_find(c,candidate.members[i].key)))return dl_result_capture_postcommit_error(c,transaction,pairs,n);
    memset(&c->batch,0,sizeof c->batch);return 1;
}
int dl_result_capture_active_key(dl_result_capture *c,size_t proposal,const char *call,char key[65]) {
    if(!dl_result_capture_owner(c)||!call)return 0;
    for(unsigned i=0;i<DL_RESULT_CAPTURE_MAX_LIVE;i++)if(c->live[i]&&c->live[i]->disk.proposal_sequence==proposal&&!strcmp(c->live[i]->call,call)){
        memcpy(key,c->live[i]->disk.key,65);return dl_result_capture_hex(key);
    }
    return 0;
}
static ah_status dl_result_capture_pending_bad(dl_result_capture *c) {
    if(dl_result_capture_owner(c)) {
        c->admission_closed=1;
        /* A malformed input may not identify one ticket reliably. Revoke all
         * still-live unreturned bindings in this coordinator's lease. Existing
         * raw/source commits are not undone or blanket-rejected by this health
         * transition. Preserve original operation/source hashes and COMMIT fact. */
        for(unsigned i=0;i<DL_RESULT_CAPTURE_MAX_LIVE;i++) {
            dl_result_capture_ticket *t=c->live[i];
            if(!t||!t->pending_bound||t->returned)continue;
            t->pending_bound=0;t->reconcile_failed=1;
            t->disk.flags&=~DL_RESULT_CAPTURE_PENDING_ACK;
            t->disk.flags|=DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG|DL_RESULT_CAPTURE_RECONCILE_FAILED;
            t->disk.phase=DL_RESULT_CAPTURE_QUARANTINE;
            /* If storage fails, the failed rebind remains failed and admission
             * stays closed. Cold historical ACKs NEVER recreate hot tickets;
             * cold_read always forbids replay and exact-key prepare uses O_EXCL. */
            if(t->fd>=0)(void)dl_result_capture_metadata(t);
        }
    }
    return AH_FAILED;
}
ah_status dl_result_capture_bind_pending(dl_result_capture *c,const J *source,const char source_hash[65],
        uint64_t transaction,dl_result_capture_pending_outcome outcome) {
    if(!dl_result_capture_owner(c)||c->admission_closed||!transaction||!dl_result_capture_hex(source_hash))return dl_result_capture_pending_bad(c);
    J *pending=dl_result_capture_field(source,"pending"),*args=dl_result_capture_field(source,"pending_arguments");
    J *operation=dl_result_capture_field(source,AH_PENDING_OPERATION_KEY);
    if(!json_object_is_type(pending,json_type_string)||!json_object_is_type(args,json_type_string)||
       !json_object_is_type(operation,json_type_string))return dl_result_capture_pending_bad(c);
    const char *id=json_object_get_string(pending),*raw=json_object_get_string(args),*op=json_object_get_string(operation);
    if((size_t)json_object_get_string_len(pending)!=strlen(id)||
       (size_t)json_object_get_string_len(args)!=strlen(raw)||json_object_get_string_len(operation)!=64||!dl_result_capture_hex(op))return dl_result_capture_pending_bad(c);
    dl_result_capture_ticket *t=NULL;
    for(unsigned i=0;i<DL_RESULT_CAPTURE_MAX_LIVE;i++)if(c->live[i]&&!strcmp(c->live[i]->call,id)) {
        if(t)return dl_result_capture_pending_bad(c);t=c->live[i];
    }
    if(!t||t->returned||!(t->disk.authority&2)||t->fd<0)return dl_result_capture_pending_bad(c);
    J *messages=dl_result_capture_field(source,"messages");
    if(!json_object_is_type(messages,json_type_array)||t->disk.proposal_sequence>=json_object_array_length(messages))return dl_result_capture_pending_bad(c);
    J *calls=dl_result_capture_field(json_object_array_get_idx(messages,(size_t)t->disk.proposal_sequence),"tool_calls");
    unsigned matched=0;
    if(!json_object_is_type(calls,json_type_array))return dl_result_capture_pending_bad(c);
    for(size_t i=0;i<json_object_array_length(calls);i++)matched+=dl_result_capture_string(json_object_array_get_idx(calls,i),"id",t->call);
    char args_hash[65],op_hash[65];
    if(matched!=1||!dl_result_capture_hash_text(raw,1024*1024,args_hash)||strcmp(args_hash,t->disk.args_hash))return dl_result_capture_pending_bad(c);
    dc_sha256(op,64,op_hash);
    if(t->pending_bound) {
        if(outcome==DL_RESULT_CAPTURE_PENDING_ACKED&&t->disk.pending_transaction==transaction&&
            !strcmp(t->disk.operation_hash,op_hash)&&!strcmp(t->disk.pending_source_hash,source_hash))return AH_DONE;
        return dl_result_capture_pending_bad(c);
    }
    memcpy(t->disk.operation_hash,op_hash,65);memcpy(t->disk.pending_source_hash,source_hash,65);
    t->disk.pending_transaction=transaction;
    if(outcome!=DL_RESULT_CAPTURE_PENDING_ACKED) {
        c->admission_closed=1;t->disk.flags|=DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG;t->disk.phase=DL_RESULT_CAPTURE_QUARANTINE;
        (void)dl_result_capture_metadata(t);return dl_result_capture_pending_bad(c);
    }
    t->disk.flags|=DL_RESULT_CAPTURE_PENDING_ACK|DL_RESULT_CAPTURE_COMMIT_OBSERVED;t->disk.observed_transaction=transaction;
    t->disk.phase=DL_RESULT_CAPTURE_PENDING_BOUND;
    if(!dl_result_capture_metadata(t)) {
        c->admission_closed=1;t->disk.flags&=~DL_RESULT_CAPTURE_PENDING_ACK;t->disk.flags|=DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG;
        t->disk.phase=DL_RESULT_CAPTURE_QUARANTINE;(void)dl_result_capture_metadata(t);return dl_result_capture_pending_bad(c);
    }
    t->pending_bound=1;return AH_DONE;
}
ah_status dl_result_capture_dispatch_ready(dl_result_capture *c,const char key[65],const char operation[65]) {
    if(!dl_result_capture_owner(c)||c->admission_closed||!dl_result_capture_hex(key)||!dl_result_capture_hex(operation))return AH_DENIED;
    dl_result_capture_ticket *t=dl_result_capture_find(c,key);char hash[65];dc_sha256(operation,64,hash);
    if(!t||t->returned||!t->pending_bound||!(t->disk.flags&DL_RESULT_CAPTURE_PENDING_ACK)||
        (t->disk.flags&DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG)||strcmp(hash,t->disk.operation_hash))return AH_DENIED;
    return dl_result_capture_stop(c);
}
static void dl_result_capture_finish(void *user,void *opaque,const ah_tool_reservation_finish_v1 *v) {
    dl_result_capture *c=user;dl_result_capture_ticket *t=opaque;if(!dl_result_capture_owner(c)||!t||t->owner!=c)return;
    char hash[65];
    if(v->disposition==AH_RESERVATION_NOT_DISPATCHED&&!t->returned)t->disk.phase=DL_RESULT_CAPTURE_NOT_DISPATCHED;
    else if(v->disposition==AH_RESERVATION_PAIRED_COMMITTED&&t->returned&&!t->capture_failed&&!t->reconcile_failed&&t->acked&&
        v->sequence==t->disk.source_sequence&&dl_result_capture_pair_hash(v->message,(size_t)t->disk.pair_bound,hash)&&!strcmp(hash,t->disk.loop_pair_hash))t->disk.phase=DL_RESULT_CAPTURE_PAIRED;
    else t->disk.phase=DL_RESULT_CAPTURE_QUARANTINE;
    if(t->fd>=0&&!dl_result_capture_metadata(t))c->admission_closed=1;
    if(t->fd>=0)dl_result_capture_storage_closefd(t->fd);
    if(t->next_hold)c->options.host.next_request_release(c->options.host.user,t->next_hold);
    if(t->route_hold)c->options.host.route_release(c->options.host.user,t->route_hold);
    for(unsigned i=0;i<DL_RESULT_CAPTURE_MAX_LIVE;i++)if(c->live[i]==t)c->live[i]=NULL;
    free(t); /* Files survive finish; no raw bytes/logs leave private root. */
}
ah_status dl_result_capture_open(const dl_result_capture_options *o,dl_result_capture **out) {
    if(!out)return AH_FAILED;*out=NULL;
    if(!o||!dl_result_capture_hex(o->scope)||!dl_result_capture_hex(o->run)||!dl_result_capture_hex(o->principal)||!o->quota_bytes||
        !o->quota_files||o->quota_files>4096||!o->host.is_coordinator||!o->host.is_coordinator(o->host.user)||!o->host.stop||!o->host.route_acquire||!o->host.route_release||
        !o->host.next_request_acquire||!o->host.next_request_release)return AH_FAILED;
    dl_result_capture *c=calloc(1,sizeof *c);if(!c)return AH_FAILED;c->root=c->lock=-1;c->options=*o;c->coordinator=pthread_self();
    if(!dl_result_capture_storage_open(c))goto failed;
    c->service=(ah_tool_reservation_v1){AH_TOOL_RESERVATION_ABI,sizeof c->service,c,dl_result_capture_prepare,dl_result_capture_returned,dl_result_capture_finish};
    *out=c;return AH_DONE;
failed:
    if(c->lock>=0)dl_result_capture_storage_closefd(c->lock);if(c->root>=0)dl_result_capture_storage_closefd(c->root);free(c);return AH_FAILED;
}
const ah_tool_reservation_v1 *dl_result_capture_service(dl_result_capture *c) { return c?&c->service:NULL; }
int dl_result_capture_close(dl_result_capture *c) {
    if(!dl_result_capture_owner(c))return 0;for(unsigned i=0;i<DL_RESULT_CAPTURE_MAX_LIVE;i++)if(c->live[i])return 0;
    dl_result_capture_storage_closefd(c->lock);dl_result_capture_storage_closefd(c->root);free(c);return 1;
}
/* Cold decoder: never source/route/authority inference from a filename. */
static int dl_result_capture_decode(unsigned char b[DL_RESULT_CAPTURE_PAGE],dl_result_capture_cold_record *r) {
    char actual[65],expected[65];memcpy(expected,b+DL_RESULT_CAPTURE_PAGE-64,64);expected[64]=0;
    memset(b+DL_RESULT_CAPTURE_PAGE-64,0,64);dc_sha256(b,DL_RESULT_CAPTURE_PAGE,actual);
    if(strcmp(expected,actual)||memcmp(b,"DCRAW02",7))return 0;
    memset(r,0,sizeof *r);r->revision=dl_result_capture_get64(b+8);r->phase=(unsigned)dl_result_capture_get64(b+16);
    r->raw_status=(ah_status)dl_result_capture_get64(b+24);r->raw_bytes=dl_result_capture_get64(b+32);r->raw_bound=dl_result_capture_get64(b+40);
    r->pair_bound=dl_result_capture_get64(b+48);r->flags=(unsigned)dl_result_capture_get64(b+64);
    r->source_sequence=dl_result_capture_get64(b+72);r->proposal_sequence=dl_result_capture_get64(b+80);r->source_transaction=dl_result_capture_get64(b+88);r->observed_transaction=dl_result_capture_get64(b+96);
    r->authority=(unsigned)dl_result_capture_get64(b+104);r->parallel_attempt=(unsigned)dl_result_capture_get64(b+112);r->pending_transaction=dl_result_capture_get64(b+120);
    char *fields[]={r->key,r->scope,r->run,r->principal,r->route,r->call_hash,r->args_hash,
        r->raw_hash,r->loop_pair_hash,r->canonical_pair_hash,r->next_descriptor,r->session_hash,r->name_hash,r->operation_hash,r->pending_source_hash};
    for(size_t i=0;i<sizeof fields/sizeof *fields;i++){memcpy(fields[i],b+128+64*i,64);fields[i][64]=0;}
    r->replay_forbidden=1;
    return r->revision&&r->phase>=DL_RESULT_CAPTURE_READY&&r->phase<=DL_RESULT_CAPTURE_PENDING_BOUND&&r->raw_bound&&r->raw_bound<=DL_RESULT_CAPTURE_MAX_RAW&&
        r->pair_bound&&r->pair_bound<=DL_RESULT_CAPTURE_MAX_RAW&&r->raw_bytes<=r->raw_bound&&
        dl_result_capture_hex(r->key)&&dl_result_capture_hex(r->scope)&&dl_result_capture_hex(r->run)&&dl_result_capture_hex(r->principal)&&dl_result_capture_hex(r->route)&&
        dl_result_capture_hex(r->call_hash)&&dl_result_capture_hex(r->args_hash)&&dl_result_capture_hex(r->session_hash)&&dl_result_capture_hex(r->name_hash)&&dl_result_capture_hex(r->next_descriptor)&&
        !(r->flags&~(DL_RESULT_CAPTURE_NULL|DL_RESULT_CAPTURE_CAPTURE_FAILED|DL_RESULT_CAPTURE_SOURCE_ACK|DL_RESULT_CAPTURE_HAS_RAW|DL_RESULT_CAPTURE_RECONCILE_FAILED|DL_RESULT_CAPTURE_COMMIT_OBSERVED|DL_RESULT_CAPTURE_PENDING_ACK|DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG))&&
        (!(r->flags&DL_RESULT_CAPTURE_SOURCE_ACK)||(dl_result_capture_hex(r->loop_pair_hash)&&dl_result_capture_hex(r->canonical_pair_hash)&&r->source_transaction))&&
        r->authority<=3&&
        (!(r->flags&(DL_RESULT_CAPTURE_PENDING_ACK|DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG))||(dl_result_capture_hex(r->operation_hash)&&dl_result_capture_hex(r->pending_source_hash)&&r->pending_transaction))&&
        (!(r->flags&DL_RESULT_CAPTURE_PENDING_ACK)||(!(r->flags&DL_RESULT_CAPTURE_PENDING_UNCERTAIN_FLAG)&&(r->authority&2)))&&
        (r->phase!=DL_RESULT_CAPTURE_PAIRED||!(r->authority&2)||(r->flags&DL_RESULT_CAPTURE_PENDING_ACK))&&
        (r->phase!=DL_RESULT_CAPTURE_PAIRED||((r->flags&(DL_RESULT_CAPTURE_SOURCE_ACK|DL_RESULT_CAPTURE_HAS_RAW|DL_RESULT_CAPTURE_CAPTURE_FAILED|DL_RESULT_CAPTURE_RECONCILE_FAILED))==(DL_RESULT_CAPTURE_SOURCE_ACK|DL_RESULT_CAPTURE_HAS_RAW)));
}
ah_status dl_result_capture_cold_read(dl_result_capture *c,const char key[65],dl_result_capture_cold_record *out) {
    if(!dl_result_capture_owner(c)||!dl_result_capture_hex(key)||!out)return AH_FAILED;char name[80];snprintf(name,sizeof name,"cap-%s",key);
    int fd=dl_result_capture_storage_readopen(c,name);if(fd<0)return AH_FAILED;
    unsigned char a[DL_RESULT_CAPTURE_PAGE],b[DL_RESULT_CAPTURE_PAGE];dl_result_capture_cold_record x,y;int ok=0;
    if(!dl_result_capture_private(fd,0)){dl_result_capture_storage_closefd(fd);return AH_FAILED;}
    int va=dl_result_capture_read(fd,a,sizeof a,0)&&dl_result_capture_decode(a,&x);
    int vb=dl_result_capture_read(fd,b,sizeof b,DL_RESULT_CAPTURE_PAGE)&&dl_result_capture_decode(b,&y);
    dl_result_capture_cold_record *best=va&&(!vb||x.revision>=y.revision)?&x:vb?&y:NULL;
    if(best&&!strcmp(best->key,key)&&!strcmp(best->scope,c->options.scope)&&!strcmp(best->principal,c->options.principal)) {
        ok=dl_result_capture_storage_extent(fd,DL_RESULT_CAPTURE_DATA_OFFSET+best->raw_bound);
        if(ok&&(best->flags&DL_RESULT_CAPTURE_HAS_RAW)) {
            unsigned char *raw=malloc(best->raw_bytes?best->raw_bytes:1);char hash[65];
            ok=raw&&dl_result_capture_read(fd,raw,(size_t)best->raw_bytes,DL_RESULT_CAPTURE_DATA_OFFSET);
            if(ok){dc_sha256(raw,(size_t)best->raw_bytes,hash);ok=!strcmp(hash,best->raw_hash);}free(raw);
        }
        if(ok)*out=*best;
    }
    dl_result_capture_storage_closefd(fd);return ok?AH_DONE:AH_FAILED;
}
