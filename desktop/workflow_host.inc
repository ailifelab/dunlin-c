static const char *workflow_asset_root(extension_state *host){
    return host->managed_assets?host->managed_assets:host->assets;
}

static int64_t workflow_generation(dc_store *s,extension_state *host){
#ifdef DUNLIN_WITH_DSH
    if(!host||!host->node||!dc_worker_alive(host->dsh))return 0;
    const char *root=workflow_asset_root(host);
    if(!root)return 0;
    char entry[PATH_MAX];
    int length=snprintf(entry,sizeof entry,"%s/hosts/node-dsh/workflow-worker.mjs",root);
    if(length<0||length>=(int)sizeof entry||access(entry,R_OK))return 0;
#if defined(__linux__)
    if(access("/usr/libexec/dunlin-scoped-exec",X_OK)||access("/usr/bin/bwrap",X_OK))return 0;
#endif
    sqlite3_stmt *q=prep(s,"SELECT generation FROM compatibility_environment WHERE desired=1 AND state='ready'");
    int64_t generation=q&&sqlite3_step(q)==SQLITE_ROW?sqlite3_column_int64(q,0):0;
    sqlite3_finalize(q);
    return generation;
#else
    (void)s;(void)host;
    return 0;
#endif
}

int64_t dc_extensions_workflow_generation(dc_store *s){
    extension_state *host=dc_extensions_scope_enter(s);
    int64_t generation=workflow_generation(s,host);
    dc_extensions_scope_leave(host);
    return generation;
}

int64_t dc_extensions_ptc_generation(dc_store *s){
    extension_state *host=dc_extensions_scope_enter(s);
    int64_t generation=workflow_generation(s,host);
    if(generation){
        char entry[PATH_MAX];
        int length=snprintf(entry,sizeof entry,"%s/hosts/node-dsh/ptc-worker.mjs",workflow_asset_root(host));
        if(length<0||length>=(int)sizeof entry||access(entry,R_OK))generation=0;
    }
    dc_extensions_scope_leave(host);
    return generation;
}

static int workflow_remove(const char *path,const struct stat *info,int type,struct FTW *position){
    (void)info;(void)type;(void)position;
    return remove(path);
}

int dc_extensions_workflow_cleanup(char *home){
    int ok=!home||nftw(home,workflow_remove,16,FTW_DEPTH|FTW_PHYS|FTW_MOUNT)==0;
    free(home);
    return ok;
}

void dc_extensions_workflow_recover_homes(dc_store *s){
    char root[PATH_MAX];
    int length=snprintf(root,sizeof root,"%s/Compatibility/dsh",s->directory);
    struct stat info;
    if(length<0||length>=(int)sizeof root||lstat(root,&info)||!S_ISDIR(info.st_mode)||
       info.st_uid!=geteuid()||(info.st_mode&077))return;
    DIR *directory=opendir(root);
    if(!directory)return;
    const char *alphabet="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    struct dirent *entry;
    while((entry=readdir(directory))){
        const char *name=entry->d_name;
        if(strncmp(name,"workflow.",9)||strlen(name+9)!=8||strspn(name+9,alphabet)!=8)continue;
        char path[PATH_MAX];
        length=snprintf(path,sizeof path,"%s/%s",root,name);
        if(length>0&&length<(int)sizeof path&&!lstat(path,&info)&&S_ISDIR(info.st_mode)&&info.st_uid==geteuid())
            nftw(path,workflow_remove,16,FTW_DEPTH|FTW_PHYS|FTW_MOUNT);
    }
    closedir(directory);
}

#ifdef DUNLIN_WITH_DSH
static int workflow_assets(const char *root,int ptc){
    /* Pin the entrypoint and its transitive file imports before spawning Node. */
    static const struct {const char *path,*hash;int mode;} files[]={
        {"hosts/node-dsh/workflow-worker.mjs","780cb4fad1a2f4e7c57cf44785fe9a03583c5a2fbf89a27835ff463db90dacff",0},
        {"hosts/node-dsh/workflow-runtime.mjs","da10d621bdbe327bdb1c7468d9d3f74ac90c22e461f0c7dd69eab406f665c0b6",0},
        {"hosts/node-dsh/native_bridge.mjs","69c64dc8feffc7d05d183d3f1a3d36cd138000d682991846828df72d3a86a46e",-1},
        {"compat/dsh/vendor/workflow/guest.mjs","685194041adf7e55a787db84b7465b5186706dc7729bf612b1f842f9434a7138",0},
        {"hosts/node-dsh/ptc-worker.mjs","cf403657cbb5603a9dbb7bdbb53382c66f74b71acbe18932c3038377a8c7c416",1},
    };
    for(size_t i=0;i<sizeof files/sizeof files[0];i++){
        if(files[i].mode>=0&&files[i].mode!=ptc)continue;
        char path[PATH_MAX],resolved[PATH_MAX],hash[65];
        int length=snprintf(path,sizeof path,"%s/%s",root,files[i].path);
        if(length<0||length>=(int)sizeof path||!realpath(path,resolved)||strcmp(path,resolved)||
           !compatibility_file_digest(path,1048576,hash)||strcmp(hash,files[i].hash))return 0;
    }
    return 1;
}
#endif

static dc_worker *open_extension_script(dc_store *s,int64_t generation,unsigned timeout,uint64_t deadline,
    const dc_hooks *hooks,char **home,char **failure,int ptc){
    *home=NULL;
    *failure=NULL;
#ifdef DUNLIN_WITH_DSH
    if(compat_cancelled(hooks)){
        *failure=strdup("cancelled");
        return NULL;
    }
    extension_state *host=dc_extensions_scope_enter(s);
    J *stored=NULL,*identity=NULL;
    struct stat node_file;
    /* 有系统只读映射时，持久化身份指向安装位置。执行只能使用本次核验的实际资源路径，
     * 并将路径保存在调用栈内，释放宿主锁后不再借用宿主字段。 */
    char root[PATH_MAX];
    int executable_image=-1;
    if(generation>0&&workflow_generation(s,host)==generation){
        stored=compat_stored_identity(s);
        if(compat_assets_eligible(s,stored))
            identity=compat_observe_identity(s,host,host->node,str(stored,"assetDigest"),&node_file,deadline,&executable_image,root);
    }
    dc_extensions_scope_leave(host);
    const char *error="workflow_engine_changed";
    dc_worker *worker=NULL;
    if(compat_cancelled(hooks)||compat_deadline_expired(deadline)){
        error="cancelled";
    }else if(identity&&stored&&json_object_equal(identity,stored)){
        error="workflow_assets_changed";
        if(workflow_assets(root,ptc)){
            char cache[PATH_MAX],scratch[PATH_MAX];
            int n=snprintf(cache,sizeof cache,"%s/Compatibility/dsh",s->directory);
            int m=snprintf(scratch,sizeof scratch,"%s/Compatibility/dsh/workflow.XXXXXXXX",s->directory);
            error="workflow_home_unavailable";
            if(compat_cancelled(hooks)||compat_deadline_expired(deadline)){
                error="cancelled";
            }else if(n>0&&n<(int)sizeof cache&&m>0&&m<(int)sizeof scratch){
                *home=strdup(scratch);
                if(*home&&!mkdtemp(*home)){free(*home);*home=NULL;}
                if(*home){
#if !defined(__APPLE__)
                    const char *node=str(identity,"path");
#endif
                    error=NULL;
#if defined(__linux__)
                    dc_dsh_node_abi abi={0};
                    error=dc_dsh_linux_cached_node_abi(str(identity,"sha256"),cache,&abi);
                    struct stat current;
                    if(!error&&(lstat(node,&current)||!compat_same_file(&node_file,&current)))
                        error="workflow_engine_changed";
#endif
                    if(!error){
                        unsigned remaining=compat_timeout_remaining(deadline,timeout);
                        error="workflow_worker_start_failed";
                        if(compat_cancelled(hooks)||!remaining){
                            error="cancelled";
                        }else{
#if defined(__APPLE__)
                            worker=dc_worker_guest_open_script_macos(*home,ptc,remaining,hooks,failure);
#elif defined(__linux__)
                            const char *runtime=abi.loader[0]?abi.directory:NULL;
                            if(executable_image>=0)
                                worker=dc_script_worker_open_sealed(node,root,*home,runtime,remaining,hooks,failure,ptc,executable_image);
                            else worker=ptc?dc_ptc_worker_open_runtime(node,root,*home,runtime,remaining,hooks,failure):
                                dc_workflow_worker_open_runtime(node,root,*home,runtime,remaining,hooks,failure);
#else
                            worker=ptc?dc_dsh_ptc_worker_open(node,root,*home,cache,remaining,hooks,failure):
                                dc_dsh_workflow_worker_open(node,root,*home,cache,remaining,hooks,failure);
#endif
                        }
                    }
                }
            }
        }
    }
    if(executable_image>=0)close(executable_image);
    if(!worker&&!*failure)*failure=strdup(error);
    json_object_put(stored);
    json_object_put(identity);
    return worker;
#else
    (void)s;(void)generation;(void)timeout;(void)deadline;(void)hooks;(void)ptc;
    *failure=strdup("workflow_unavailable");
    return NULL;
#endif
}

dc_worker *dc_extensions_workflow_open(dc_store *s,int64_t generation,unsigned timeout,uint64_t deadline,
    const dc_hooks *hooks,char **home,char **failure){
    return open_extension_script(s,generation,timeout,deadline,hooks,home,failure,0);
}

dc_worker *dc_extensions_ptc_open(dc_store *s,int64_t generation,unsigned timeout,uint64_t deadline,
    const dc_hooks *hooks,char **home,char **failure){
    return open_extension_script(s,generation,timeout,deadline,hooks,home,failure,1);
}
