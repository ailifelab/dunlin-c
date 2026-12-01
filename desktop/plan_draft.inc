/* User-authored drafts share plan audit history. The session effects lease and
 * the tool grant ledger are independent of these Desktop metadata transactions. */

static J *dc_plan_draft_review(dc_store *s,const char *chat,int64_t review)
{
    sqlite3_stmt *q=prepare(s,"SELECT " DC_PLAN_REVIEW_COLUMNS DC_PLAN_REVIEW_FROM
        " WHERE r.chat=? AND d.review IS NOT NULL"
        " AND ((?2=0 AND r.state='submitted') OR r.id=?2) ORDER BY r.id DESC LIMIT 1");
    if(q){
        bind(q,1,chat);
        sqlite3_bind_int64(q,2,review);
    }
    J *out=q&&sqlite3_step(q)==SQLITE_ROW?dc_plan_review_row(q):NULL;
    sqlite3_finalize(q);
    return out;
}

static J *dc_plan_draft_get(dc_store *s,const char *chat)
{
    sqlite3_stmt *q=prepare(s,"SELECT COALESCE(d.revision,0),COALESCE(d.body,'')"
        " FROM chats c LEFT JOIN chat_plan_drafts d ON d.chat=c.id WHERE c.id=?");
    if(q)bind(q,1,chat);
    J *draft=q&&sqlite3_step(q)==SQLITE_ROW?json_object_new_object():NULL;
    if(draft){
        json_object_object_add(draft,"draftRevision",json_object_new_int64(sqlite3_column_int64(q,0)));
        json_object_object_add(draft,"plan",json_object_new_string((const char*)sqlite3_column_text(q,1)));
        J *pending=dc_plan_draft_review(s,chat,0);
        if(pending)json_object_object_add(draft,"pendingReview",pending);
    }
    sqlite3_finalize(q);
    return draft;
}

static int dc_plan_draft_write(dc_store *s,const char *chat,const char *body,int64_t version)
{
    sqlite3_stmt *q=prepare(s,"INSERT INTO chat_plan_drafts(chat,revision,body) VALUES(?,1,?)"
        " ON CONFLICT(chat) DO UPDATE SET revision=revision+1,body=excluded.body"
        " WHERE revision=? AND revision<9223372036854775807");
    if(q){
        bind(q,1,chat);
        bind(q,2,body);
        sqlite3_bind_int64(q,3,version);
    }
    int ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(q);
    return ok&&dc_plan_supersede_draft(s,chat);
}

static const char *dc_plan_draft_submit(dc_store *s,const char *chat,const char *body,
    dc_plan_mode mode,int64_t version,int64_t *review)
{
    sqlite3_stmt *q=prepare(s,"SELECT 1 FROM chat_plan_draft_reviews WHERE chat=? AND revision=?");
    if(!q)return "plan_storage_error";
    bind(q,1,chat);
    sqlite3_bind_int64(q,2,version);
    int rc=sqlite3_step(q);
    sqlite3_finalize(q);
    if(rc==SQLITE_ROW)return "plan_draft_already_reviewed";
    if(rc!=SQLITE_DONE)return "plan_storage_error";

    char sha[65];
    dc_sha256(body,strlen(body),sha);
    q=prepare(s,"INSERT INTO chat_plan_reviews(chat,run,revision,body,sha,state)"
        " VALUES(?,'',?,?,?,'submitted')");
    if(q){
        bind(q,1,chat);
        sqlite3_bind_int64(q,2,mode.revision);
        bind(q,3,body);
        bind(q,4,sha);
    }
    int ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    if(!ok)return "plan_storage_error";

    *review=sqlite3_last_insert_rowid(s->db);
    q=prepare(s,"INSERT INTO chat_plan_draft_reviews(review,chat,revision) VALUES(?,?,?)");
    if(q){
        sqlite3_bind_int64(q,1,*review);
        bind(q,2,chat);
        sqlite3_bind_int64(q,3,version);
    }
    ok=q&&sqlite3_step(q)==SQLITE_DONE;
    sqlite3_finalize(q);
    return ok?NULL:"plan_storage_error";
}

static int dc_plan_draft_decide(dc_store *s,const char *chat,int64_t id,
    const char *choice,const char *feedback,dc_plan_mode mode)
{
    sqlite3_stmt *q=prepare(s,"UPDATE chat_plan_reviews SET state=? WHERE id=? AND chat=? AND state='submitted'");
    if(q){
        bind(q,1,choice);
        sqlite3_bind_int64(q,2,id);
        bind(q,3,chat);
    }
    int ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
    sqlite3_finalize(q);
    if(ok&&feedback){
        q=prepare(s,"UPDATE chat_plan_draft_reviews SET feedback=? WHERE review=? AND chat=?");
        if(q){
            bind(q,1,feedback);
            sqlite3_bind_int64(q,2,id);
            bind(q,3,chat);
        }
        ok=q&&sqlite3_step(q)==SQLITE_DONE&&sqlite3_changes(s->db)==1;
        sqlite3_finalize(q);
    }
    if(ok&&!strcmp(choice,"approved")){
        ok=dc_plan_set(s,chat,0,mode.revision)&&dc_plan_activate(s,chat,&mode);
    }
    return ok;
}

static J *dc_plan_draft_request(dc_store *s,const char *chat,const char *op,J *request)
{
    if(!strcmp(op,"plan.draft.get")){
        J *draft=dc_plan_draft_get(s,chat);
        return dc_plan_reply(draft,draft?NULL:"plan_storage_error");
    }
    int save=!strcmp(op,"plan.draft.save"),submit=!strcmp(op,"plan.draft.submit");
    int decide=!strcmp(op,"plan.draft.decide");
    if(!save&&!submit&&!decide)return dc_plan_reply(NULL,"unsupported_operation");
    J *revision=get(request,"draftRevision"),*identifier=get(request,"review");
    const char *body=dc_plan_string(get(request,"plan"));
    const char *choice=dc_plan_string(get(request,"decision"));
    const char *sha=dc_plan_string(get(request,"sha256"));
    J *feedback_field=NULL;
    int has_feedback=json_object_object_get_ex(request,"feedback",&feedback_field);
    const char *feedback=dc_plan_string(feedback_field);
    if(!dc_plan_integer(revision,save?0:1))return dc_plan_reply(NULL,"invalid_plan_draft");
    if(save&&(!body||strlen(body)>DC_PLAN_MAX_BYTES||!ah_utf8_text(body,strlen(body))))
        return dc_plan_reply(NULL,"invalid_plan_draft");
    if(decide&&(!dc_plan_integer(identifier,1)||!sha||strlen(sha)!=64||!choice||
       (strcmp(choice,"approved")&&strcmp(choice,"returned")&&strcmp(choice,"dismissed"))||
       (has_feedback&&(!feedback||strcmp(choice,"returned")||
        strlen(feedback)>DC_PLAN_FEEDBACK_BYTES||!ah_utf8_text(feedback,strlen(feedback))))))
        return dc_plan_reply(NULL,"invalid_plan_draft_decision");
    if(!exec(s,"BEGIN IMMEDIATE"))return dc_plan_reply(NULL,"plan_storage_error");

    dc_plan_mode mode;
    J *out=NULL,*draft=NULL,*review=NULL;
    const char *error=NULL;
    int64_t version=json_object_get_int64(revision),id=json_object_get_int64(identifier);
    if(!dc_plan_read(s,chat,&mode))error="plan_chat_unavailable";
    else if(!dc_plan_idle(s,chat)||!dc_plan_can_review(s,chat))error="plan_draft_busy";
    else if(!(draft=dc_plan_draft_get(s,chat)))error="plan_storage_error";
    else if(json_object_get_int64(get(draft,"draftRevision"))!=version)
        error=decide?"plan_review_changed":"plan_draft_changed";
    else if(save){
        if(dc_plan_draft_write(s,chat,body,version))out=dc_plan_draft_get(s,chat);
    }else if(submit){
        if(!mode.active||!mode.wanted)error="plan_draft_review_unavailable";
        else{
            const char *saved=dc_plan_string(get(draft,"plan"));
            if(!dc_plan_valid_body(saved))error="invalid_plan_draft_heading";
            else error=dc_plan_draft_submit(s,chat,saved,mode,version,&id);
            if(!error)out=dc_plan_draft_review(s,chat,id);
        }
    }else{
        review=dc_plan_draft_review(s,chat,id);
        const char *stored_state=dc_plan_string(get(review,"state"));
        const char *stored_sha=dc_plan_string(get(review,"sha256"));
        if(!mode.active||!mode.wanted||!stored_state||strcmp(stored_state,"submitted")||
           !stored_sha||strcmp(stored_sha,sha)||json_object_get_int64(get(review,"draftRevision"))!=version||
           json_object_get_int64(get(review,"revision"))!=mode.revision)error="plan_review_changed";
        else if(dc_plan_draft_decide(s,chat,id,choice,feedback,mode))out=dc_plan_draft_review(s,chat,id);
    }
    json_object_put(review);
    json_object_put(draft);
    if(!error&&(!out||!exec(s,"COMMIT")))error="plan_storage_error";
    if(error)exec(s,"ROLLBACK");
    return dc_plan_reply(out,error);
}
