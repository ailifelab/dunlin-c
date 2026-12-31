#define _XOPEN_SOURCE 700
#include "internal.h"
#include "../dunlin-compact/platform/workspace_registry.h"
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* Project and chat bindings outlive individual model turns. Keep their
 * directory registrations live until the final connection to this store
 * closes. SQLite write transactions serialize changes across worker handles. */
typedef struct root_lease {
    char device[32], inode[32];
    int registration, directory;
    unsigned referenced;
    struct root_lease *next;
} root_lease;

struct dc_workspace_roots {
    pthread_mutex_t mutex;
    atomic_uint owners;
    root_lease *head;
#ifdef __APPLE__
    dc_chat_operation *chat_operations;
#endif
};

#ifdef __APPLE__
int dc_chat_operation_begin(dc_store *s,const char *chat,dc_chat_operation *operation){
    struct dc_workspace_roots *pool=s?s->roots:NULL;
    if(!pool||!chat||!operation)return 0;
    pthread_mutex_lock(&pool->mutex);
    for(dc_chat_operation *item=pool->chat_operations;item;item=item->next){
        if(!strcmp(item->chat,chat)){pthread_mutex_unlock(&pool->mutex);return 0;}
    }
    operation->chat=chat;
    operation->next=pool->chat_operations;
    pool->chat_operations=operation;
    pthread_mutex_unlock(&pool->mutex);
    return 1;
}

int dc_chat_operation_held(dc_store *s,const char *chat){
    struct dc_workspace_roots *pool=s?s->roots:NULL;
    if(!pool||!chat)return 0;
    pthread_mutex_lock(&pool->mutex);
    int held=0;
    for(dc_chat_operation *item=pool->chat_operations;item;item=item->next)
        if(!strcmp(item->chat,chat)){held=1;break;}
    pthread_mutex_unlock(&pool->mutex);
    return held;
}

void dc_chat_operation_end(dc_store *s,dc_chat_operation *operation){
    struct dc_workspace_roots *pool=s->roots;
    pthread_mutex_lock(&pool->mutex);
    dc_chat_operation **link=&pool->chat_operations;
    while(*link&&*link!=operation)link=&(*link)->next;
    if(*link)*link=operation->next;
    pthread_mutex_unlock(&pool->mutex);
}
#endif

void dc_root_unreserve(root_lease *root){
    if(!root)return;
    workspace_unregister(root->registration);
    close(root->directory);
    free(root);
}

/* Wait for existing tool snapshots before taking any database write lock. A
 * temporary registration bridges this wait and the binding transaction. */
static root_lease *reserve(const char *path,int wait){
    if(!path)return NULL;
    int fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0)return NULL;
    root_lease *root=calloc(1,sizeof *root);
    struct stat st;
    if(!root || fstat(fd,&st)){close(fd);free(root);return NULL;}
    root->directory=fd;
    root->registration=wait?workspace_register(fd):workspace_register_try(fd);
    if(root->registration<0){dc_root_unreserve(root);return NULL;}
    snprintf(root->device,sizeof root->device,"%ju",(uintmax_t)st.st_dev);
    snprintf(root->inode,sizeof root->inode,"%ju",(uintmax_t)st.st_ino);
    return root;
}

root_lease *dc_root_reserve(const char *path){return reserve(path,1);}

void dc_roots_release(struct dc_workspace_roots *pool){
    if(!pool || atomic_fetch_sub(&pool->owners,1)!=1)return;
    while(pool->head){
        root_lease *root=pool->head;
        pool->head=root->next;
        dc_root_unreserve(root);
    }
    pthread_mutex_destroy(&pool->mutex);
    free(pool);
}

void dc_roots_share(dc_store *worker,dc_store *owner){
    atomic_fetch_add(&owner->roots->owners,1);
    worker->roots=owner->roots;
}

static int retain_binding(struct dc_workspace_roots *pool,sqlite3_stmt *q,root_lease **reservation,int startup){
    const char *path=(const char *)sqlite3_column_text(q,0);
    const char *dev=(const char *)sqlite3_column_text(q,1);
    const char *ino=(const char *)sqlite3_column_text(q,2);
    if(!path || !dev || !ino)return 0;
    for(root_lease *root=pool->head;root;root=root->next){
        if(!strcmp(root->device,dev) && !strcmp(root->inode,ino)){
            root->referenced=1;
            return 1;
        }
    }
    root_lease *root=reservation?*reservation:NULL;
    if(root && !strcmp(root->device,dev) && !strcmp(root->inode,ino)){
        *reservation=NULL;
    }else{
        struct stat st;
        char d[32],i[32];
        if(stat(path,&st) || !S_ISDIR(st.st_mode))return 1; /* Offline binding. */
        snprintf(d,sizeof d,"%ju",(uintmax_t)st.st_dev);
        snprintf(i,sizeof i,"%ju",(uintmax_t)st.st_ino);
        if(strcmp(d,dev) || strcmp(i,ino))return 1; /* Replacement needs explicit relink. */
        /* A command waiting on this transaction may hold a registry snapshot.
         * Newly bound paths normally arrive with a reservation acquired earlier. */
        root=reserve(path,startup);
        if(!root)return 0;
        if(strcmp(root->device,dev) || strcmp(root->inode,ino)){dc_root_unreserve(root);return 0;}
    }
    root->referenced=1;
    root->next=pool->head;
    pool->head=root;
    return 1;
}

static int refresh(dc_store *s,root_lease **reservation,int startup){
    struct dc_workspace_roots *pool=s->roots;
    if(!pool || (!startup && sqlite3_get_autocommit(s->db)))return 0;
    pthread_mutex_lock(&pool->mutex);
    root_lease *original=pool->head;
    for(root_lease *r=original;r;r=r->next)r->referenced=0;
    sqlite3_stmt *q=NULL;
    int ok=sqlite3_prepare_v2(s->db,
        "SELECT path,device,inode FROM projects UNION SELECT c.workspace,b.device,b.inode "
        "FROM chats c JOIN chat_workspace_bindings b ON b.chat=c.id",-1,&q,NULL)==SQLITE_OK;
    int step=SQLITE_ERROR;
    while(ok && (step=sqlite3_step(q))==SQLITE_ROW)ok=retain_binding(pool,q,reservation,startup);
    sqlite3_finalize(q);
    ok=ok && step==SQLITE_DONE && (startup || sqlite3_exec(s->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK);
    if(ok){
        root_lease **slot=&pool->head;
        while(*slot){
            root_lease *r=*slot;
            if(r->referenced){slot=&r->next;continue;}
            *slot=r->next;
            dc_root_unreserve(r);
        }
    }else{
        if(!startup)sqlite3_exec(s->db,"ROLLBACK",NULL,NULL,NULL);
        while(pool->head!=original){
            root_lease *r=pool->head;
            pool->head=r->next;
            dc_root_unreserve(r);
        }
    }
    pthread_mutex_unlock(&pool->mutex);
    return ok;
}

int dc_roots_commit(dc_store *s){return refresh(s,NULL,0);}
int dc_roots_commit_reserved(dc_store *s,root_lease **reservation){return refresh(s,reservation,0);}

int dc_roots_open(dc_store *s){
    struct dc_workspace_roots *pool=calloc(1,sizeof *pool);
    if(!pool)return 0;
    if(pthread_mutex_init(&pool->mutex,NULL)){free(pool);return 0;}
    atomic_init(&pool->owners,1);
    s->roots=pool;
    return refresh(s,NULL,1);
}
