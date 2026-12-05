#ifndef DUNLIN_RESULT_CAPTURE_INTERNAL_H
#define DUNLIN_RESULT_CAPTURE_INTERNAL_H
#include <dunlin/result_capture.h>
#include <pthread.h>
#include <sys/types.h>
typedef struct json_object J;
typedef struct dl_result_capture_ticket {
    struct dl_result_capture *owner;
    int fd,returned,capture_failed,acked,reconcile_failed,pending_bound;
    void *route_hold,*next_hold;
    char call[257];
    dl_result_capture_cold_record disk;
} dl_result_capture_ticket;
typedef struct {
    char key[65],loop[65],canonical[65],raw[65];
    size_t proposal,sequence;
} dl_result_capture_member;
typedef struct {
    int active;
    uint64_t transaction;
    size_t count;
    dl_result_capture_member members[DL_RESULT_CAPTURE_MAX_LIVE];
} dl_result_capture_batch;
struct dl_result_capture {
    dl_result_capture_options options;
    int root,lock,admission_closed;
    pthread_t coordinator;
    dl_result_capture_ticket *live[DL_RESULT_CAPTURE_MAX_LIVE];
    ah_tool_reservation_v1 service;
    dl_result_capture_batch batch;
};

int dl_result_capture_private(int,int);
int dl_result_capture_write(int,const void *,size_t,off_t);
int dl_result_capture_read(int,void *,size_t,off_t);
int dl_result_capture_fullsync(int);
int dl_result_capture_quota(dl_result_capture *,uint64_t);
int dl_result_capture_allocate(int,uint64_t);
int dl_result_capture_storage_open(dl_result_capture *);
int dl_result_capture_storage_create(dl_result_capture *,const char *);
int dl_result_capture_storage_readopen(dl_result_capture *,const char *);
int dl_result_capture_storage_extent(int,uint64_t);
int dl_result_capture_storage_syncroot(dl_result_capture *);
void dl_result_capture_storage_closefd(int);
#endif
