struct dc_guest_session {
    dc_identity_catalog *catalog;
    char id[65];
    long long revision;
};

static int guest_row(dc_identity_catalog *c,J *o){
    sqlite3_stmt *q=prep(c,"SELECT nickname,revision FROM guest_profiles WHERE id=?");
    if(!q)return 0;
    bind(q,1,str(o,"id"));
    int ok=sqlite3_step(q)==SQLITE_ROW;
    if(ok){
        json_object_object_add(o,"name",json_object_new_string((const char *)sqlite3_column_text(q,0)));
        json_object_object_add(o,"guestRevision",json_object_new_int64(sqlite3_column_int64(q,1)));
    }
    sqlite3_finalize(q);
    return ok;
}

static long long guest_revision(dc_identity_catalog *c,const char *id){
    if(!c||!ident(id))return 0;
    sqlite3_stmt *q=prep(c,"SELECT revision FROM guest_profiles JOIN identities USING(id) "
                           "WHERE id=? AND kind='guest' AND hidden=0");
    if(!q)return 0;
    bind(q,1,id);
    long long rev=sqlite3_step(q)==SQLITE_ROW?sqlite3_column_int64(q,0):0;
    sqlite3_finalize(q);
    return rev;
}

static void guest_random_id(char out[33]){
    unsigned char bytes[16];
    sqlite3_randomness(sizeof bytes,bytes);
    for(int i=0;i<16;i++)snprintf(out+i*2,3,"%02x",bytes[i]);
}

dc_guest_match_v1 *dc_guest_candidate_v1(dc_identity_catalog *c,const char *opaque,
                                         const char *candidate,int certain){
    if(!c)return NULL;
    dc_guest_match_v1 *match=calloc(1,sizeof *match);
    if(!match)return NULL;
    guest_random_id(match->temporary);
    if(certain==1&&opaque&&*opaque&&guest_revision(c,candidate)>0)
        strcpy(match->candidate,candidate);
    return match;
}

dc_guest_session *dc_guest_bind(dc_identity_catalog *c,const char *id,long long revision){
    if(revision<=0||guest_revision(c,id)!=revision)return NULL;
    dc_guest_session *s=calloc(1,sizeof *s);
    if(s){s->catalog=c;s->revision=revision;strcpy(s->id,id);}
    return s;
}

void dc_guest_close(dc_guest_session *s){free(s);}

long long dc_guest_resolve(const dc_guest_session *s,char id[65],char directory[PATH_MAX]){
    if(!s||guest_revision(s->catalog,s->id)!=s->revision)return 0;
    strcpy(id,s->id);
    char canonical[PATH_MAX];
    return snprintf(directory,PATH_MAX,"%s/Identities/%s",s->catalog->root,id)<PATH_MAX&&
           realpath(directory,canonical)&&!strcmp(directory,canonical)?s->revision:0;
}

static int guest_change(dc_identity_catalog *c,const char *op,const char *id,long long rev,const char *name){
    int create=!strcmp(op,"create"),promote=!strcmp(op,"promote");
    if(sqlite3_exec(c->db,"BEGIN IMMEDIATE",NULL,NULL,NULL)!=SQLITE_OK)return 0;
    char path[PATH_MAX],key[40];
    int made=0,ok=0;
    sqlite3_stmt *q=NULL;
    if(create){
        if(sqlite3_exec(c->db,"CREATE TABLE IF NOT EXISTS guest_profiles("
            "id TEXT PRIMARY KEY,nickname TEXT NOT NULL,revision INTEGER NOT NULL)",NULL,NULL,NULL)!=SQLITE_OK)goto finish;
        strcpy(key,"guest-");
        guest_random_id(key+6);
        id=key;
        if(snprintf(path,sizeof path,"%s/Identities/%s",c->root,id)>=(int)sizeof path||mkdir(path,0700))goto finish;
        made=1;
        /* 保留旧 UNIQUE 约束，内部键与可重复的展示昵称分开。 */
        q=prep(c,"INSERT INTO identities(id,name,kind) VALUES(?1,CAST(?1 AS BLOB),'guest')");
        if(q)bind(q,1,id);
        if(!step(q))goto finish;
        q=prep(c,"INSERT INTO guest_profiles(nickname,id,revision) VALUES(?,?,1)");
    }else{
        if(rev<=0||guest_revision(c,id)!=rev)goto finish;
        q=prep(c,promote?"UPDATE identities SET name=?,kind='person' WHERE id=? AND kind='guest' AND hidden=0":
                         "UPDATE guest_profiles SET nickname=?,revision=revision+1 WHERE id=?");
    }
    if(q){bind(q,1,name);bind(q,2,id);}
    if(!step(q)||sqlite3_changes(c->db)!=1)goto finish;
    if(promote){
        /* 删除修订记录使所有旧绑定失效。正式身份从未收到访客的授权对象。 */
        q=prep(c,"DELETE FROM guest_profiles WHERE id=?");
        if(q)bind(q,1,id);
        if(!step(q)||sqlite3_changes(c->db)!=1)goto finish;
    }
    ok=sqlite3_exec(c->db,"COMMIT",NULL,NULL,NULL)==SQLITE_OK;
finish:
    if(!ok){
        sqlite3_exec(c->db,"ROLLBACK",NULL,NULL,NULL);
        if(made)rmdir(path);
    }
    return ok;
}

char *dc_guest_manage(dc_identity_catalog *c,const char *op,const char *id,long long rev,
                      const char *name,int confirmed,dc_guest_admin_check check,void *context){
    if(!c||!op||!name)return NULL;
    int valid=!strcmp(op,"create")||!strcmp(op,"rename")||
              (!strcmp(op,"promote")&&confirmed==1&&*name);
    int ok=valid&&strlen(name)<=128&&(!*name||ah_utf8_text(name,strlen(name)))&&
           check&&check(context)==1&&guest_change(c,op,id,rev,name);
    J *o=reply(ok,ok?NULL:"guest_change_denied",ok?list(c):NULL);
    char *out=o?strdup(json_object_to_json_string_ext(o,JSON_C_TO_STRING_PLAIN)):NULL;
    json_object_put(o);
    return out;
}
