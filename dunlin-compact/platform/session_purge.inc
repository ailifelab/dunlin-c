/* Builtin POSIX session store only. The directory gate excludes checkpoint
 * writers while the journal is prepared, applied or recovered. */
typedef struct json_object purge_json;

static purge_json *purge_field(purge_json *object,const char *key) {
    purge_json *value=NULL;
    return json_object_object_get_ex(object,key,&value)?value:NULL;
}

static const char *purge_text(purge_json *value) {
    if(!json_object_is_type(value,json_type_string))return NULL;
    const char *text=json_object_get_string(value);
    return strlen(text)==(size_t)json_object_get_string_len(value)?text:NULL;
}

static int purge_equal(const char *actual,const char *expected) {
    return actual && !strcmp(actual,expected);
}

static int purge_hash(const char *value) {
    return value && strlen(value)==64 && strspn(value,"0123456789abcdef")==64;
}

static int purge_file(const char *file,char id[65]) {
    size_t length=strlen(file);
    int temporary=*file=='.';
    const char *suffix=temporary?".tmp":".json";
    size_t extra=strlen(suffix)+(size_t)temporary;
    if(length<=extra || length-extra>64 || strcmp(file+length-strlen(suffix),suffix))return 0;
    memcpy(id,file+temporary,length-extra);
    id[length-extra]=0;
    return valid_id(id)?(temporary?2:1):0;
}

static const char *purge_owner(purge_json *state,const char *id) {
    const char *owner=purge_text(purge_field(state,DUNLIN_SESSION_OWNER));
    const char *conversation=purge_text(purge_field(state,DUNLIN_SESSION_PUBLIC));
    const char *profile=purge_text(purge_field(state,DUNLIN_SESSION_PROFILE));
    if(!dunlin_session_token(owner)||!dunlin_session_token(conversation)||!purge_hash(profile))
        return NULL;
    char derived[65];
    dunlin_person_session_id(owner,conversation,profile,derived);
    return !strcmp(derived,id)?owner:NULL;
}

static void purge_digest(purge_json *object,char hash[65]) {
    const char *wire=json_object_to_json_string_ext(object,JSON_C_TO_STRING_PLAIN);
    if(wire)dunlin_profile_sha256(wire,strlen(wire),hash);
    else hash[0]=0;
}

static int purge_add(purge_json *object,const char *key,purge_json *value) {
    if(value) {
        json_object_object_add(object,key,value);
        if(purge_field(object,key)==value)return 1;
    }
    json_object_put(value);
    return 0;
}

static int purge_append(purge_json *array,purge_json *value) {
    if(value && !json_object_array_add(array,value))return 1;
    json_object_put(value);
    return 0;
}

static int purge_order(const void *first,const void *second) {
    purge_json *const *a=first,*const *b=second;
    return strcmp(purge_text(purge_field(*a,"file")),purge_text(purge_field(*b,"file")));
}

static purge_json *purge_plan(int dir,const char *owner) {
    int descriptor=openat(dir,".",O_DIRECTORY|O_CLOEXEC|O_RDONLY);
    if(descriptor<0)return NULL;
    DIR *directory=fdopendir(descriptor);
    if(!directory) {close(descriptor);return NULL;}
    purge_json *plan=json_object_new_object(),*files=json_object_new_array();
    int ok=plan && purge_add(plan,"owner",json_object_new_string(owner));
    if(ok)ok=purge_add(plan,"files",files);
    else json_object_put(files);
    size_t unresolved=0;
    while(ok) {
        errno=0;
        struct dirent *entry=readdir(directory);
        if(!entry) {ok=!errno;break;}
        char id[65];
        if(!purge_file(entry->d_name,id))continue;
        purge_json *state=NULL;
        read_state(dir,entry->d_name,&state,0);
        const char *person=state?purge_owner(state,id):NULL;
        if(!person)++unresolved;
        else if(!strcmp(person,owner)) {
            char digest[65];purge_digest(state,digest);
            purge_json *row=json_object_new_object();
            if(!row || !*digest || !purge_add(row,"file",json_object_new_string(entry->d_name)) ||
               !purge_add(row,"digest",json_object_new_string(digest))) {
                json_object_put(row);ok=0;
            } else ok=purge_append(files,row);
        }
        json_object_put(state);
    }
    closedir(directory);
    if(ok && unresolved<=INT64_MAX && purge_add(plan,"unresolved",json_object_new_int64((int64_t)unresolved))) {
        json_object_array_sort(files,purge_order);
        return plan;
    }
    json_object_put(plan);
    return NULL;
}

static int purge_summary(purge_json *plan,dunlin_session_purge_preview *out) {
    purge_json *files=purge_field(plan,"files"),*unknown=purge_field(plan,"unresolved");
    if(!json_object_is_type(files,json_type_array)||!json_object_is_type(unknown,json_type_int))return 0;
    int64_t count=json_object_get_int64(unknown);
    if(count<0 || (uint64_t)count>SIZE_MAX)return 0;
    dunlin_session_purge_preview result={0};
    result.unresolved_files=(size_t)count;
    const char *prior="";
    for(size_t i=0;i<(size_t)json_object_array_length(files);++i) {
        purge_json *entry=json_object_array_get_idx(files,i);
        const char *file=purge_text(purge_field(entry,"file"));
        char id[65];
        int kind=file?purge_file(file,id):0;
        if(!kind || strcmp(prior,file)>=0 || !purge_hash(purge_text(purge_field(entry,"digest"))))return 0;
        prior=file;
        if(kind==1)++result.checkpoints;
        else ++result.temporary_files;
    }
    purge_digest(plan,result.token);
    if(!*result.token)return 0;
    *out=result;
    return 1;
}

static int purge_save(int dir,const char *file,purge_json *value) {
    session writer={.dir=dir,.lock=-1,.gate=-1};
    snprintf(writer.file,sizeof writer.file,"%s",file);
    strcpy(writer.tmp,".person-purge-write");
    return save(&writer,value)==0;
}

static dunlin_session_purge_status purge_lock(const ah_session_service *service,int *gate) {
    if(!service || service->open!=begin || !service->ctx)return DUNLIN_SESSION_PURGE_INVALID;
    ah_status status=lock_store(((store *)service->ctx)->dir,1,gate);
    return status==AH_DONE?DUNLIN_SESSION_PURGE_OK:
        status==AH_BUSY?DUNLIN_SESSION_PURGE_BUSY:DUNLIN_SESSION_PURGE_STORAGE;
}

dunlin_session_purge_status dunlin_posix_preview_purge(const ah_session_service *service,
    const char *owner,dunlin_session_purge_preview *out) {
    if(!valid_id(owner)||!out)return DUNLIN_SESSION_PURGE_INVALID;
    int gate;
    dunlin_session_purge_status status=purge_lock(service,&gate);
    if(status!=DUNLIN_SESSION_PURGE_OK)return status;
    int dir=((store *)service->ctx)->dir;
    struct stat st;
    if(!fstatat(dir,PURGE_PENDING,&st,AT_SYMLINK_NOFOLLOW))status=DUNLIN_SESSION_PURGE_RECOVERY_REQUIRED;
    else if(errno!=ENOENT)status=DUNLIN_SESSION_PURGE_STORAGE;
    else {
        purge_json *plan=purge_plan(dir,owner);
        if(!plan || !purge_summary(plan,out))status=DUNLIN_SESSION_PURGE_STORAGE;
        json_object_put(plan);
    }
    close(gate);
    return status;
}

static int purge_verified_files(int dir,purge_json *plan,const char *owner) {
    purge_json *files=purge_field(plan,"files");
    for(size_t i=0;i<(size_t)json_object_array_length(files);++i) {
        purge_json *row=json_object_array_get_idx(files,i),*state=NULL;
        const char *file=purge_text(purge_field(row,"file"));
        char id[65],digest[65];
        purge_file(file,id);
        if(read_state(dir,file,&state,0)!=AH_DONE)return 0;
        if(!state)continue;
        purge_digest(state,digest);
        int exact=purge_equal(purge_owner(state,id),owner) &&
            purge_equal(purge_text(purge_field(row,"digest")),digest);
        json_object_put(state);
        if(!exact)return 0;
    }
    for(size_t i=0;i<(size_t)json_object_array_length(files);++i) {
        const char *file=purge_text(purge_field(json_object_array_get_idx(files,i),"file"));
        if(unlinkat(dir,file,0)) {
            if(errno!=ENOENT)return 0;
        }
#ifdef DUNLIN_SESSION_PURGE_FAULTS
        else {
            extern void dunlin_test_purge_after_unlink(void);
            dunlin_test_purge_after_unlink();
        }
#endif
    }
    return fsync(dir)==0;
}

static purge_json *purge_receipt(const dunlin_session_purge_preview *summary) {
    purge_json *receipt=json_object_new_object();
    if(receipt && purge_add(receipt,"token",json_object_new_string(summary->token)) &&
       purge_add(receipt,"checkpoints",json_object_new_int64((int64_t)summary->checkpoints)) &&
       purge_add(receipt,"temporary",json_object_new_int64((int64_t)summary->temporary_files)) &&
       purge_add(receipt,"unresolved",json_object_new_int64((int64_t)summary->unresolved_files)))return receipt;
    json_object_put(receipt);
    return NULL;
}

static int purge_read_receipt(purge_json *receipt,const char *token,dunlin_session_purge_preview *preview) {
    if(!purge_equal(purge_text(purge_field(receipt,"token")),token))return 0;
    size_t counts[3];
    const char *names[]={"checkpoints","temporary","unresolved"};
    for(unsigned i=0;i<3;i++) {
        purge_json *value=purge_field(receipt,names[i]);
        if(!json_object_is_type(value,json_type_int))return 0;
        int64_t count=json_object_get_int64(value);
        if(count<0 || (uint64_t)count>SIZE_MAX)return 0;
        counts[i]=(size_t)count;
    }
    memcpy(preview->token,token,65);
    preview->checkpoints=counts[0];preview->temporary_files=counts[1];preview->unresolved_files=counts[2];
    return 1;
}

static dunlin_session_purge_status purge_apply_locked(int dir,const char *owner,const char *request,
    const char *token,dunlin_session_purge_preview *out) {
    char receipt_file[80],receipt_key[65];
    dunlin_profile_session_id(request,"person-purge-v1",owner,"","",receipt_key);
    snprintf(receipt_file,sizeof receipt_file,".%s.receipt",receipt_key);
    purge_json *intent=NULL,*receipt=NULL,*owned_plan=NULL;
    dunlin_session_purge_status result=DUNLIN_SESSION_PURGE_STORAGE;
    dunlin_session_purge_preview summary;
    if(read_state(dir,PURGE_PENDING,&intent,0)!=AH_DONE) {
        result=DUNLIN_SESSION_PURGE_RECOVERY_REQUIRED;goto done;
    }
    purge_json *plan=purge_field(intent,"plan");
    if(intent && (!purge_equal(purge_text(purge_field(intent,"request")),request) ||
                  !purge_equal(purge_text(purge_field(plan,"owner")),owner))) {
        result=DUNLIN_SESSION_PURGE_BUSY;goto done;
    }
    if(read_state(dir,receipt_file,&receipt,0)!=AH_DONE)goto done;
    if(receipt) {
        if(!purge_read_receipt(receipt,token,&summary)) {
            result=DUNLIN_SESSION_PURGE_STALE;goto done;
        }
        result=DUNLIN_SESSION_PURGE_ALREADY_COMPLETED;
    } else {
        if(!intent) {
            plan=owned_plan=purge_plan(dir,owner);
            if(!plan || !purge_summary(plan,&summary))goto done;
            if(strcmp(summary.token,token)) {result=DUNLIN_SESSION_PURGE_STALE;goto done;}
            intent=json_object_new_object();
            if(!intent || !purge_add(intent,"request",json_object_new_string(request)) ||
               !purge_add(intent,"plan",json_object_get(plan)))goto done;
            if(!purge_save(dir,PURGE_PENDING,intent)) {result=DUNLIN_SESSION_PURGE_RECOVERY_REQUIRED;goto done;}
        } else if(!purge_summary(plan,&summary) || strcmp(summary.token,token)) {
            result=DUNLIN_SESSION_PURGE_STALE;goto done;
        }
        result=DUNLIN_SESSION_PURGE_RECOVERY_REQUIRED;
        if(fsync(dir) || !purge_verified_files(dir,plan,owner))goto done;
        receipt=purge_receipt(&summary);
        if(!receipt || !purge_save(dir,receipt_file,receipt))goto done;
        result=DUNLIN_SESSION_PURGE_OK;
    }
    if(intent && (fsync(dir) || unlinkat(dir,PURGE_PENDING,0) || fsync(dir))) {
        result=DUNLIN_SESSION_PURGE_RECOVERY_REQUIRED;goto done;
    }
    *out=summary;
done:
    json_object_put(owned_plan);
    json_object_put(intent);
    json_object_put(receipt);
    return result;
}

dunlin_session_purge_status dunlin_posix_apply_purge(const ah_session_service *service,const char *owner,
    const char *request,const char *token,dunlin_session_purge_preview *out) {
    if(!valid_id(owner)||!valid_id(request)||!purge_hash(token)||!out)return DUNLIN_SESSION_PURGE_INVALID;
    int gate;
    dunlin_session_purge_status result=purge_lock(service,&gate);
    if(result!=DUNLIN_SESSION_PURGE_OK)return result;
    result=purge_apply_locked(((store *)service->ctx)->dir,owner,request,token,out);
    close(gate);
    return result;
}
