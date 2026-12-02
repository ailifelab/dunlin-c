/* Private Skill drafts share the Skill registry transaction domain. */
enum { DRAFT_SKILL_BYTES=32768, DRAFT_PROPOSAL_TEXT_BYTES=16384 };
static const char *const draft_lists[]={"steps","checks","redactions"};
static const char blank_draft[]="{\"title\":\"\",\"applicability\":\"\",\"steps\":[],\"checks\":[],\"redactions\":[]}";

static int equal(const char *a,const char *b){
 return a&&b&&!strcmp(a,b);
}
static int digest_text(const char *text){
 return text&&strlen(text)==64&&strspn(text,"0123456789abcdef")==64;
}
static int whole_number(J *value,int64_t minimum){
 return json_object_is_type(value,json_type_int)&&json_object_get_int64(value)>=minimum&&
    json_object_get_uint64(value)<=INT64_MAX;
}
static int turn_opening(J *message){
 return equal(str(message,"role"),"user")&&!get(message,AH_STEP_INPUT_MESSAGE_KEY);
}

static int paired_turn(J *messages,size_t first,size_t end,unsigned *tools){
 *tools=0;
 for(size_t i=first+1;i<end;i++){
  J *row=json_object_array_get_idx(messages,i),*calls=get(row,"tool_calls");
  const char *role=str(row,"role");
  if(!equal(role,"assistant")){
   if(equal(role,"user")&&get(row,AH_STEP_INPUT_MESSAGE_KEY))continue;
   return 0;
  }
  if(!calls)continue;
  if(!json_object_is_type(calls,json_type_array))return 0;
  size_t count=json_object_array_length(calls);
  if(count>end-i-1)return 0;
  for(size_t step=0;step<count;step++){
   J *call=json_object_array_get_idx(calls,step);
   J *result=json_object_array_get_idx(messages,i+1+step);
   if(!equal(str(result,"role"),"tool")||!equal(str(call,"id"),str(result,"tool_call_id")))return 0;
  }
  *tools+=(unsigned)count;
  i+=count;
 }
 return 1;
}

static J *draft_chat_state(dc_store *s,const char *chat){
 sqlite3_stmt *q=prep(s,"SELECT c.state FROM chats c LEFT JOIN chat_properties p ON p.chat=c.id"
     " WHERE c.id=? AND COALESCE(p.archived,0)=0");
 if(q)bind(q,1,chat);
 J *state=NULL;
 if(q&&sqlite3_step(q)==SQLITE_ROW){
  int size=sqlite3_column_bytes(q,0);
  if(size>0&&size<=8388608)state=dunlin_json_parse((const char*)sqlite3_column_text(q,0),(size_t)size);
 }
 sqlite3_finalize(q);
 return state;
}

static J *draft_source_from_state(J *state,const char *chat,int64_t end,const char *source_hash,J **proposal){
 J *messages=get(state,"messages"),*source=NULL;
 int version=json_object_get_int(get(state,"version"));
 if(!json_object_is_type(messages,json_type_array)||(version!=1&&version!=2))goto done;
 size_t count=json_object_array_length(messages);
 if((uint64_t)end>=count)goto done;
 size_t last=(size_t)end;
 J *answer=json_object_array_get_idx(messages,last);
 const char *display=str(answer,"content");
 if(!equal(str(answer,"role"),"assistant")||!display||!*display||get(answer,"tool_calls"))goto done;
 if(last+1<count){
  if(!turn_opening(json_object_array_get_idx(messages,last+1)))goto done;
 }else if(!json_object_is_type(get(state,"active"),json_type_boolean)||
          json_object_get_boolean(get(state,"active"))||get(state,"pending")||get(state,"sealed")||
          json_object_get_int(get(state,"status"))!=AH_DONE)goto done;
 size_t first=last;
 while(first&&!turn_opening(json_object_array_get_idx(messages,first)))first--;
 if(!turn_opening(json_object_array_get_idx(messages,first)))goto done;
 char hash[65];
 dc_sha256(display,strlen(display),hash);
 if(source_hash&&strcmp(hash,source_hash))goto done;

 J *failures=dc_outcomes_copy(state,count);
 if(!failures)goto done;
 int failed=0;
 for(size_t i=0;i<json_object_array_length(failures);i++){
  J *row=json_object_array_get_idx(failures,i);
  if(json_object_get_int64(get(row,"message"))<=end&&
     json_object_get_int64(get(row,"through"))>=(int64_t)first){failed=1;break;}
 }
 json_object_put(failures);
 unsigned tools=0;
 if(failed||!paired_turn(messages,first,last,&tools))goto done;

 J *span=json_object_new_array();
 if(!span)goto done;
 for(size_t i=first;i<=last;i++){
  J *row=json_object_get(json_object_array_get_idx(messages,i));
  if(json_object_array_add(span,row)){
   json_object_put(row);
   json_object_put(span);
   goto done;
  }
 }
 const char *canonical=json_object_to_json_string_ext(span,JSON_C_TO_STRING_PLAIN);
 char turn_hash[65];
 dc_sha256(canonical,strlen(canonical),turn_hash);
 json_object_put(span);
 source=json_object_new_object();
 if(source){
  json_object_object_add(source,"chat",json_object_new_string(chat));
  json_object_object_add(source,"start",json_object_new_int64((int64_t)first));
  json_object_object_add(source,"end",json_object_new_int64(end));
  json_object_object_add(source,"sha256",json_object_new_string(hash));
  json_object_object_add(source,"turnHash",json_object_new_string(turn_hash));
  json_object_object_add(source,"toolCalls",json_object_new_int64(tools));
  if(proposal){
   const char *user=str(json_object_array_get_idx(messages,first),"content");
   if(valid(user,DRAFT_PROPOSAL_TEXT_BYTES)&&valid(display,DRAFT_PROPOSAL_TEXT_BYTES)&&
      strlen(user)+strlen(display)<=DRAFT_PROPOSAL_TEXT_BYTES){
    J *pair=json_object_new_object();
    if(pair){
     J *prompt=json_object_new_string(user),*answer=json_object_new_string(display);
     if(prompt&&answer){
      json_object_object_add(pair,"user",prompt);
      json_object_object_add(pair,"assistant",answer);
      *proposal=pair;
     }else{json_object_put(prompt);json_object_put(answer);json_object_put(pair);}
    }
   }
  }
 }
done:
 return source;
}

static J *draft_source(dc_store *s,const char *chat,int64_t end,const char *source_hash,J **proposal){
 if(!valid(chat,64)||!digest_text(source_hash)||end<1)return NULL;
 J *state=draft_chat_state(s,chat);
 J *source=draft_source_from_state(state,chat,end,source_hash,proposal);
 json_object_put(state);
 return source;
}

static J *latest_draft_suggestion(dc_store *s,const char *chat){
 if(!valid(chat,64))return NULL;
 J *state=draft_chat_state(s,chat),*messages=get(state,"messages");
 size_t count=json_object_is_type(messages,json_type_array)?json_object_array_length(messages):0;
 J *source=count>1?draft_source_from_state(state,chat,(int64_t)(count-1),NULL,NULL):NULL;
 json_object_put(state);
 if(source&&json_object_get_int64(get(source,"toolCalls"))==0){json_object_put(source);return NULL;}
 return source;
}

static J *draft_suggest(dc_store *s,const char *chat){
 J *source=latest_draft_suggestion(s,chat),*suggestion=NULL;
 if(source){
  const char *raw=json_object_to_json_string_ext(source,JSON_C_TO_STRING_PLAIN);
  char id[65];
  dc_sha256(raw,strlen(raw),id);
  sqlite3_stmt *q=prep(s,"SELECT 1 FROM skill_drafts WHERE id=?");
  if(q)bind(q,1,id);
  int rc=q?sqlite3_step(q):SQLITE_ERROR;
  sqlite3_finalize(q);
  if(rc!=SQLITE_ROW&&rc!=SQLITE_DONE){json_object_put(source);return reply(0,"storage_error",NULL);}
  if(rc==SQLITE_DONE){
   suggestion=json_object_new_object();
   if(suggestion){
    json_object_object_add(suggestion,"chat",json_object_get(get(source,"chat")));
    json_object_object_add(suggestion,"sequence",json_object_get(get(source,"end")));
    json_object_object_add(suggestion,"sourceHash",json_object_get(get(source,"sha256")));
    json_object_object_add(suggestion,"turnHash",json_object_get(get(source,"turnHash")));
   }
  }
 }
 json_object_put(source);
 return reply(1,NULL,suggestion);
}

static J *draft_row(dc_store *s,const char *id){
 sqlite3_stmt *q=prep(s,"SELECT d.source,d.content,d.revision,d.version,d.digest,"
     " EXISTS(SELECT 1 FROM skill_versions v WHERE v.source='learned:'||d.id"
     " AND v.package=json_extract(d.content,'$.title') AND v.version=d.version AND v.digest=d.digest)"
     " FROM skill_drafts d WHERE d.id=? AND d.discarded=0");
 if(q)bind(q,1,id);
 J *result=NULL;
 if(q&&sqlite3_step(q)==SQLITE_ROW){
  J *source=dunlin_json_parse((const char*)sqlite3_column_text(q,0),(size_t)sqlite3_column_bytes(q,0));
  J *content=dunlin_json_parse((const char*)sqlite3_column_text(q,1),(size_t)sqlite3_column_bytes(q,1));
  if(json_object_is_type(source,json_type_object)&&json_object_is_type(content,json_type_object)){
   result=json_object_get(content);
   const char *version=(const char*)sqlite3_column_text(q,3);
   json_object_object_add(result,"id",json_object_new_string(id));
   json_object_object_add(result,"source",json_object_get(source));
   json_object_object_add(result,"revision",json_object_new_int64(sqlite3_column_int64(q,2)));
   json_object_object_add(result,"approved",json_object_new_boolean(*version!=0));
   if(*version){
    json_object_object_add(result,"installed",json_object_new_boolean(sqlite3_column_int(q,5)));
    json_object_object_add(result,"version",json_object_new_string(version));
    json_object_object_add(result,"digest",json_object_new_string((const char*)sqlite3_column_text(q,4)));
   }
  }
  json_object_put(source);json_object_put(content);
 }
 sqlite3_finalize(q);
 return result;
}
static int draft_source_current(dc_store *s,J *draft){
 J *stored=get(draft,"source");
 J *current=draft_source(s,str(stored,"chat"),json_object_get_int64(get(stored,"end")),str(stored,"sha256"),NULL);
 int same=current&&json_object_equal(stored,current);
 json_object_put(current);
 return same;
}
const char *dc_skills_draft_proposal_source(dc_store *s,const char *id,int64_t revision,J **proposal){
 if(proposal)*proposal=NULL;
 if(!digest_text(id)||revision<1)return "invalid_skill_draft_proposal";
 J *draft=draft_row(s,id),*pair=NULL,*current=NULL;
 const char *error="skill_draft_changed";
 if(draft&&!json_object_get_boolean(get(draft,"approved"))&&
    json_object_get_int64(get(draft,"revision"))==revision){
  J *stored=get(draft,"source");
  current=draft_source(s,str(stored,"chat"),json_object_get_int64(get(stored,"end")),
                           str(stored,"sha256"),proposal?&pair:NULL);
  if(!current||!json_object_equal(stored,current))error="skill_draft_source_unavailable";
  else if(proposal&&!pair)error="skill_draft_proposal_text_unavailable";
  else error=NULL;
 }
 json_object_put(current);json_object_put(draft);
 if(proposal&&!error)*proposal=pair;
 else json_object_put(pair);
 return error;
}
static J *draft_create(dc_store *s,J *request,int suggested){
 J *sequence=get(request,"sequence");
 if(!whole_number(sequence,1))return reply(0,"skill_draft_source_unavailable",NULL);
 if(!sql(s,"BEGIN IMMEDIATE"))return reply(0,"storage_error",NULL);
 const char *chat=str(request,"chat"),*hash=str(request,"sourceHash");
 J *source=suggested?latest_draft_suggestion(s,chat):draft_source(s,chat,json_object_get_int64(sequence),hash,NULL);
 if(suggested&&source&&(!json_object_equal(sequence,get(source,"end"))||!equal(hash,str(source,"sha256"))||
    !equal(str(request,"turnHash"),str(source,"turnHash")))){
  json_object_put(source);source=NULL;
 }
 if(!source){sql(s,"ROLLBACK");return reply(0,"skill_draft_source_unavailable",NULL);}
 const char *raw=json_object_to_json_string_ext(source,JSON_C_TO_STRING_PLAIN);
 char id[65];
 dc_sha256(raw,strlen(raw),id);
 sqlite3_stmt *q=prep(s,suggested?
     "INSERT INTO skill_drafts(id,source,content) VALUES(?,?,?) ON CONFLICT(id) DO NOTHING":
     "INSERT INTO skill_drafts(id,source,content) VALUES(?,?,?)"
     " ON CONFLICT(id) DO UPDATE SET discarded=0,revision=skill_drafts.revision+1"
     " WHERE skill_drafts.discarded=1 AND skill_drafts.source=excluded.source"
     " AND skill_drafts.version='' AND skill_drafts.revision<9223372036854775807");
 if(q){bind(q,1,id);bind(q,2,raw);bind(q,3,blank_draft);}
 int ok=step(q);
 if(suggested&&ok&&sqlite3_changes(s->db)==0){
  sql(s,"ROLLBACK");json_object_put(source);return reply(0,"skill_draft_changed",NULL);
 }
 J *draft=ok?draft_row(s,id):NULL;
 int same=draft&&json_object_equal(get(draft,"source"),source);
 json_object_put(source);
 if(!same||!sql(s,"COMMIT")){
  sql(s,"ROLLBACK");json_object_put(draft);return reply(0,"storage_error",NULL);
 }
 return reply(1,NULL,draft);
}
static J *draft_fields(J *r,int include_redactions){
 const char *title=str(r,"title"),*applicability=str(r,"applicability");
 if(!title||strlen(title)>128||!ah_utf8_text(title,strlen(title))||!applicability||
    strlen(applicability)>2048||!ah_utf8_text(applicability,strlen(applicability)))return NULL;
 J *content=json_object_new_object();
 if(!content)return NULL;
 json_object_object_add(content,"title",json_object_get(get(r,"title")));
 json_object_object_add(content,"applicability",json_object_get(get(r,"applicability")));
 for(size_t i=0;i<(include_redactions?3u:2u);i++){
  J *items=get(r,draft_lists[i]);
  if(!json_object_is_type(items,json_type_array))goto invalid;
  for(size_t row=0;row<json_object_array_length(items);row++){
   J *value=json_object_array_get_idx(items,row);
   const char *text=json_object_is_type(value,json_type_string)?json_object_get_string(value):NULL;
   if(!valid(text,DRAFT_SKILL_BYTES)||strlen(text)!=(size_t)json_object_get_string_len(value))goto invalid;
  }
  json_object_object_add(content,draft_lists[i],json_object_get(items));
 }
 if(strlen(json_object_to_json_string_ext(content,JSON_C_TO_STRING_PLAIN))<=DRAFT_SKILL_BYTES)return content;
invalid:
 json_object_put(content);
 return NULL;
}
static J *draft_content(J *r){return draft_fields(r,1);}
static J *draft_update(dc_store *s,J *request,const char *id,int64_t revision){
 J *content=draft_content(request);
 if(!content)return reply(0,"invalid_skill_draft_content",NULL);
 if(!sql(s,"BEGIN IMMEDIATE")){json_object_put(content);return reply(0,"storage_error",NULL);}
 sqlite3_stmt *q=prep(s,"UPDATE skill_drafts SET content=?,revision=revision+1"
     " WHERE id=? AND revision=? AND version='' AND discarded=0 AND revision<9223372036854775807");
 if(q){
  bind(q,1,json_object_to_json_string_ext(content,JSON_C_TO_STRING_PLAIN));
  bind(q,2,id);sqlite3_bind_int64(q,3,revision);
 }
 int ok=step(q)&&sqlite3_changes(s->db)==1;
 json_object_put(content);
 J *updated=ok?draft_row(s,id):NULL;
 if(!updated||!sql(s,"COMMIT")){
  sql(s,"ROLLBACK");json_object_put(updated);
  return reply(0,ok?"storage_error":"skill_draft_changed",NULL);
 }
 return reply(1,NULL,updated);
}

static int append_draft(char *body,size_t *used,const char *text){
 size_t length=strlen(text);
 if(length>DRAFT_SKILL_BYTES-*used)return 0;
 memcpy(body+*used,text,length+1);
 *used+=length;
 return 1;
}
static char *approved_body(J *draft){
 const char *title=str(draft,"title"),*applicability=str(draft,"applicability");
 J *steps=get(draft,"steps"),*checks=get(draft,"checks");
 if(!valid(title,128)||!valid(applicability,2048)||
    !json_object_is_type(steps,json_type_array)||!json_object_is_type(checks,json_type_array)||
    !json_object_array_length(steps)||!json_object_array_length(checks))return NULL;
 char *body=malloc(DRAFT_SKILL_BYTES+1);
 if(!body)return NULL;
 size_t used=0;
 int ok=append_draft(body,&used,"# ")&&append_draft(body,&used,title)&&
    append_draft(body,&used,"\n\n## 适用条件\n")&&append_draft(body,&used,applicability);
 const char *const headers[]={"\n\n## 执行步骤\n","\n\n## 验证\n"};
 for(size_t i=0;ok&&i<2;i++){
  J *items=i==0?steps:checks;
  ok=append_draft(body,&used,headers[i]);
  for(size_t k=0;ok&&k<json_object_array_length(items);k++){
   const char *text=json_object_get_string(json_object_array_get_idx(items,k));
   ok=text&&append_draft(body,&used,"- ")&&append_draft(body,&used,text)&&append_draft(body,&used,"\n");
  }
 }
 if(!ok){free(body);return NULL;}
 return body;
}
J *dc_skills_draft_proposal_fields(J *answer){
 if(!json_object_is_type(answer,json_type_object)||json_object_object_length(answer)!=5)return NULL;
 J *content=draft_content(answer);
 if(!content)return NULL;
 char *preview=approved_body(content);
 if(!preview){json_object_put(content);return NULL;}
 free(preview);
 return content;
}
static J *draft_installation(const char *source,const char *title,const char *version,const char *digest){
 J *out=json_object_new_object();
 if(out){
  json_object_object_add(out,"source",json_object_new_string(source));
  json_object_object_add(out,"package",json_object_new_string(title));
  json_object_object_add(out,"version",json_object_new_string(version));
  json_object_object_add(out,"digest",json_object_new_string(digest));
 }
 return out;
}
static J *draft_approve(dc_store *s,const char *id,int64_t revision){
 if(!sql(s,"BEGIN IMMEDIATE"))return reply(0,"storage_error",NULL);
 J *draft=draft_row(s,id),*out=NULL;
 const char *error="skill_draft_changed";
 char source[80];
 snprintf(source,sizeof source,"learned:%s",id);
 if(!draft||json_object_get_int64(get(draft,"revision"))!=revision)goto done;
 const char *title=str(draft,"title");
 if(json_object_get_boolean(get(draft,"approved"))){
  error="skill_draft_uninstalled";
  if(!json_object_get_boolean(get(draft,"installed")))goto done;
  out=draft_installation(source,title,str(draft,"version"),str(draft,"digest"));
  goto done;
 }
 error="skill_draft_source_unavailable";
 if(!draft_source_current(s,draft))goto done;
 char *body=approved_body(draft);
 error="skill_draft_review_incomplete";
 if(!body)goto done;
 char digest[65],version[64];
 dc_sha256(body,strlen(body),digest);
 snprintf(version,sizeof version,"1.0.0+%.24s",digest);
 sqlite3_stmt *q=prep(s,"INSERT INTO skill_versions(source,package,version,digest,name,description,body,resources)"
     " VALUES(?,?,?,?,?,?,?,'[]')");
 if(q){
  const char *values[]={source,title,version,digest,title,str(draft,"applicability"),body};
  for(int i=0;i<7;i++)bind(q,i+1,values[i]);
 }
 int ok=step(q);
 free(body);
 error="storage_error";
 if(ok){
  q=prep(s,"UPDATE skill_drafts SET version=?,digest=? WHERE id=? AND revision=? AND version='' AND discarded=0");
  if(q){bind(q,1,version);bind(q,2,digest);bind(q,3,id);sqlite3_bind_int64(q,4,revision);}
  ok=step(q)&&sqlite3_changes(s->db)==1;
 }
 if(ok)out=draft_installation(source,title,version,digest);
done:
 json_object_put(draft);
 if(!out){sql(s,"ROLLBACK");return reply(0,error,NULL);}
 if(!sql(s,"COMMIT")){sql(s,"ROLLBACK");json_object_put(out);return reply(0,"storage_error",NULL);}
 return reply(1,NULL,out);
}
/* Learned Skills have exactly one approved version and no resource blobs.
 * Keep the private review record and remove only this package and its bindings. */
static J *uninstall_learned_skill(dc_store *s,J *request,const char *scope){
 const char *source=str(request,"source"),*package=str(request,"package"),
            *version=str(request,"version"),*digest=str(request,"digest");
 if(strcmp(scope,"global")||!source||strncmp(source,"learned:",8)||!digest_text(source+8)||
    !valid(package,128)||!valid(version,128)||!digest_text(digest))
  return reply(0,"invalid_skill_uninstall",NULL);
 if(!sql(s,"BEGIN IMMEDIATE"))return reply(0,"storage_error",NULL);
 sqlite3_stmt *q=prep(s,"DELETE FROM skill_versions WHERE source=?1 AND package=?2"
     " AND version=?3 AND digest=?4 AND EXISTS(SELECT 1 FROM skill_drafts d"
     " WHERE d.id=?5 AND d.discarded=0 AND json_extract(d.content,'$.title')=?2"
     " AND d.version=?3 AND d.digest=?4)");
 if(q){bind(q,1,source);bind(q,2,package);bind(q,3,version);bind(q,4,digest);bind(q,5,source+8);}
 const char *error=NULL;
 if(!step(q))error="storage_error";
 else if(sqlite3_changes(s->db)!=1)error="skill_uninstall_changed";
 else{
  q=prep(s,"DELETE FROM skill_bindings WHERE source=? AND package=?");
  if(q){bind(q,1,source);bind(q,2,package);}
  if(!step(q)||!sql(s,"COMMIT"))error="storage_error";
 }
 if(error)sql(s,"ROLLBACK");
 return reply(!error,error,NULL);
}

static J *draft_listing(dc_store *s,J *request){
 J *before=get(request,"before"),*limit_value=get(request,"limit");
 const char *chat=str(request,"chat");
 if((before&&!whole_number(before,1))||(limit_value&&!whole_number(limit_value,1))||
    (get(request,"chat")&&!valid(chat,64)))return reply(0,"invalid_skill_draft_cursor",NULL);
 int64_t limit=limit_value?json_object_get_int64(limit_value):20;
 if(limit>30)return reply(0,"invalid_skill_draft_cursor",NULL);
 sqlite3_stmt *q=prep(s,"SELECT d.rowid,d.id,d.source,d.content,d.version,d.revision,"
     " c.id IS NOT NULL AND coalesce(p.archived,0)=0 FROM skill_drafts d"
     " LEFT JOIN chats c ON c.id=json_extract(d.source,'$.chat') LEFT JOIN chat_properties p ON p.chat=c.id"
     " WHERE d.discarded=0 AND (?1=0 OR d.rowid<?1) AND (?2='' OR json_extract(d.source,'$.chat')=?2)"
     " ORDER BY d.rowid DESC LIMIT ?3");
 if(q){sqlite3_bind_int64(q,1,before?json_object_get_int64(before):0);bind(q,2,chat);sqlite3_bind_int64(q,3,limit+1);}
 J *rows=json_object_new_array(),*page=json_object_new_object();
 if(!rows||!page){sqlite3_finalize(q);json_object_put(rows);json_object_put(page);return reply(0,"out_of_memory",NULL);}
 int64_t cursor=0;int rc=SQLITE_ERROR;
 while(q&&(rc=sqlite3_step(q))==SQLITE_ROW){
  if((int64_t)json_object_array_length(rows)==limit)break;
  J *source=dunlin_json_parse((const char*)sqlite3_column_text(q,2),(size_t)sqlite3_column_bytes(q,2));
  J *content=dunlin_json_parse((const char*)sqlite3_column_text(q,3),(size_t)sqlite3_column_bytes(q,3));
  const char *title=str(content,"title"),*version=(const char*)sqlite3_column_text(q,4);
  J *row=json_object_new_object();
  if(!row||!json_object_is_type(source,json_type_object)||!title){
   json_object_put(row);json_object_put(source);json_object_put(content);rc=SQLITE_ERROR;break;
  }
  json_object_object_add(row,"id",json_object_new_string((const char*)sqlite3_column_text(q,1)));
  json_object_object_add(row,"source",source);
  json_object_object_add(row,"title",json_object_new_string(title));
  json_object_object_add(row,"revision",json_object_new_int64(sqlite3_column_int64(q,5)));
  json_object_object_add(row,"approved",json_object_new_boolean(*version!=0));
  json_object_object_add(row,"chatAvailable",json_object_new_boolean(sqlite3_column_int(q,6)));
  if(*version)json_object_object_add(row,"version",json_object_new_string(version));
  json_object_array_add(rows,row);json_object_put(content);cursor=sqlite3_column_int64(q,0);
 }
 sqlite3_finalize(q);
 if(rc!=SQLITE_ROW&&rc!=SQLITE_DONE){json_object_put(rows);json_object_put(page);return reply(0,"skill_draft_list_unavailable",NULL);}
 json_object_object_add(page,"items",rows);
 if(rc==SQLITE_ROW)json_object_object_add(page,"nextBefore",json_object_new_int64(cursor));
 return reply(1,NULL,page);
}

static J *draft_discard(dc_store *s,const char *id,int64_t revision){
 sqlite3_stmt *q=prep(s,"UPDATE skill_drafts SET discarded=1,content=?,revision=revision+1"
     " WHERE id=? AND revision=? AND discarded=0 AND version='' AND revision<9223372036854775807");
 if(q){bind(q,1,blank_draft);bind(q,2,id);sqlite3_bind_int64(q,3,revision);}
 if(!step(q))return reply(0,"storage_error",NULL);
 return sqlite3_changes(s->db)==1?reply(1,NULL,json_object_new_boolean(1)):reply(0,"skill_draft_changed",NULL);
}

#include "sharing.inc"

static J *draft_request(dc_store *s,J *request,const char *op){
 if(equal(op,"skills.drafts.suggest"))return draft_suggest(s,str(request,"chat"));
 if(equal(op,"skills.drafts.acceptSuggestion"))return draft_create(s,request,1);
 if(equal(op,"skills.drafts.create"))return draft_create(s,request,0);
 if(equal(op,"skills.drafts.list"))return draft_listing(s,request);
 const char *id=str(request,"id");
 if(!digest_text(id))return reply(0,"invalid_skill_draft_id",NULL);
 if(equal(op,"skills.drafts.get")){
  J *draft=draft_row(s,id);
  return draft?reply(1,NULL,draft):reply(0,"skill_draft_not_found",NULL);
 }
 J *expected=get(request,"revision");
 if(!whole_number(expected,1))return reply(0,"invalid_skill_draft_revision",NULL);
 int64_t revision=json_object_get_int64(expected);
 if(equal(op,"skills.drafts.update"))return draft_update(s,request,id,revision);
 if(equal(op,"skills.drafts.approve"))return draft_approve(s,id,revision);
 if(equal(op,"skills.drafts.discard"))return draft_discard(s,id,revision);
 if(equal(op,"skills.drafts.sharePreview"))return draft_share(s,request,id,revision,0);
 if(equal(op,"skills.drafts.shareExport"))return draft_share(s,request,id,revision,1);
 return reply(0,"unsupported_operation",NULL);
}
