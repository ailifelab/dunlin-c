/* macOS 旧包的显式修复适配器。只认已核验的原包和有界、无外部引用的数据。
 * 目录与文件仍由共享的私有目录和防链接检查打开。审核摘要不含资料正文。 */
static int compat_original_bound(dc_store *s,const char *name,const char *version,const char *digest){
 sqlite3_stmt *q=prep(s,
  "SELECT v.version,v.digest,v.files,v.path,v.quarantined,json_extract(v.manifest,'$.engines.host')"
  " FROM extension_bindings b LEFT JOIN extension_versions v"
  " ON b.source=v.source AND b.package=v.package AND b.version=v.version WHERE b.package=?");
 if(!q)return 0;
 bind(q,1,name);
 char path[PATH_MAX],actual[65],canonical[PATH_MAX];
 int n=snprintf(path,sizeof path,"%s/extension-store/%s",s->directory,digest);
 int ok=n>0&&(size_t)n<sizeof path&&sqlite3_step(q)==SQLITE_ROW&&
    eq((const char*)sqlite3_column_text(q,0),version)&&eq((const char*)sqlite3_column_text(q,1),digest)&&
    eq((const char*)sqlite3_column_text(q,3),path)&&!sqlite3_column_int(q,4)&&
    eq((const char*)sqlite3_column_text(q,5),"node-dsh")&&realpath(path,canonical)&&eq(canonical,path);
 if(ok){
  const char *raw=(const char*)sqlite3_column_text(q,2);
  size_t length=(size_t)sqlite3_column_bytes(q,2);
  if(raw)dc_sha256(raw,length,actual);
  J *files=raw&&eq(actual,digest)?dunlin_json_parse(raw,length):NULL;
  ok=files&&dc_package_verify(path,files)&&sqlite3_step(q)==SQLITE_DONE;
  json_object_put(files);
 }
 sqlite3_finalize(q);
 return ok;
}

static int compat_original_save(int dest,const char *package,const char *file,J *files,
                                size_t *total,const char *bytes,size_t size){
 if(size>COMPAT_PROFILE_MAX_TOTAL-*total)return 0;
 char digest[65];
 dc_sha256(bytes,size,digest);
 J *item=json_object_new_object();
 if(!item||!put(item,"package",json_object_new_string(package))||
    !put(item,"file",json_object_new_string(file))||!put(item,"sha256",json_object_new_string(digest))||
    json_object_array_add(files,item)){json_object_put(item);return 0;}
 *total+=size;
 return dest<0||compat_profile_write_file(dest,file,bytes,size);
}

static int presentation_number(J *,const char *,double);
static int compat_original_theme(J *theme){
 J *choice=NULL,*glass=get(theme,"glass");
 if(!json_object_is_type(theme,json_type_object)||!json_object_object_get_ex(theme,"skin",&choice))return 0;
 const char *skin=str(theme,"skin");
 if(choice&&!eq(skin,"catppuccin-latte")&&!eq(skin,"catppuccin-frappe")&&
    !eq(skin,"catppuccin-macchiato")&&!eq(skin,"catppuccin-mocha"))return 0;
 if(json_object_object_length(theme)==1)return 1;
 J *v=get(theme,"version");
 return json_object_object_length(theme)==3&&json_object_is_type(v,json_type_int)&&json_object_get_int64(v)==1&&
    json_object_is_type(glass,json_type_object)&&json_object_object_length(glass)==5&&
    json_object_is_type(get(glass,"enabled"),json_type_boolean)&&
    (eq(str(glass,"mode"),"mica")||eq(str(glass,"mode"),"compat"))&&
    presentation_number(glass,"blur",40)&&presentation_number(glass,"frost",100)&&presentation_number(glass,"brightness",100);
}

static int compat_original_empty(J *obj,const char *key){
 J *v=get(obj,key);
 return json_object_is_type(v,json_type_array)&&!json_object_array_length(v);
}

static int compat_original_key(const char *id,char type){
 return id&&id[0]==type&&id[1]&&strlen(id)<=48&&strspn(id,"abcdefghijklmnopqrstuvwxyz0123456789")==strlen(id);
}

/* 只接受原版声明的纯数据字段。可选字段缺省和显式空集合等价，非空外部引用
 * 需单独审核，不能通过资料迁移隐式授予文件、仓库或会话访问权。 */
static int compat_original_optional(J *obj,const char *key,enum json_type type,int *count){
 J *v=NULL;
 if(!json_object_object_get_ex(obj,key,&v))return 1;
 (*count)++;
 return type==json_type_string?str(obj,key)!=NULL:
        type==json_type_array?compat_original_empty(obj,key):json_object_is_type(v,type);
}

static int compat_original_tasks(J *tasks,J *ids,int depth){
 if(!json_object_is_type(tasks,json_type_array)||json_object_array_length(tasks)>4096)return 0;
 for(size_t i=0;i<json_object_array_length(tasks);i++){
  J *t=json_object_array_get_idx(tasks,i),*field=NULL;
  int count=2;
  if(!str(t,"text")||!json_object_is_type(get(t,"done"),json_type_boolean))return 0;
  if(json_object_object_get_ex(t,"id",&field)){
   const char *id=json_text(field,40);
   if(!id||!*id||strspn(id,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=strlen(id)||
      get(ids,id)||!put(ids,id,json_object_new_boolean(1)))return 0;
   count++;
  }
  if(json_object_object_get_ex(t,"subs",&field)){
   if(depth||!compat_original_tasks(field,ids,1))return 0;
   count++;
  }
  static const char *const metadata[]={"note","created","updated","type","due"};
  for(size_t j=0;j<sizeof metadata/sizeof *metadata;j++)
   if(!compat_original_optional(t,metadata[j],json_type_string,&count))return 0;
  if(!compat_original_optional(t,"links",json_type_array,&count)||
     !compat_original_optional(t,"files",json_type_array,&count)||json_object_object_length(t)!=count)return 0;
 }
 return 1;
}

static int compat_original_card(J *card){
 int count=9;
 if(!str(card,"t")||!str(card,"updatedAt")||!json_object_is_type(get(card,"order"),json_type_int)||
    !compat_original_empty(card,"links")||!compat_original_empty(card,"repos")||
    !compat_original_optional(card,"archivedAt",json_type_string,&count)||
    !compat_original_optional(card,"pending",json_type_boolean,&count)||
    !compat_original_optional(card,"notes",json_type_string,&count))return 0;
 static const char *const references[]={"files","webLinks","related","relOff"};
 for(size_t i=0;i<sizeof references/sizeof *references;i++)
  if(!compat_original_optional(card,references[i],json_type_array,&count))return 0;
 J *notes=NULL;
 if(json_object_object_get_ex(card,"noteItems",&notes)){
  if(!json_object_is_type(notes,json_type_array)||json_object_array_length(notes)>4096)return 0;
  for(size_t i=0;i<json_object_array_length(notes);i++){
   J *item=json_object_array_get_idx(notes,i);
   int fields=2;
   if(!str(item,"t")||!str(item,"v")||!compat_original_optional(item,"pin",json_type_boolean,&fields)||
      !compat_original_optional(item,"off",json_type_boolean,&fields)||json_object_object_length(item)!=fields)return 0;
  }
  count++;
 }
 if(json_object_object_length(card)!=count)return 0;
 J *ids=json_object_new_object();
 int ok=ids&&compat_original_tasks(get(card,"tasks"),ids,0);
 json_object_put(ids);
 return ok;
}

/* 看板中的仓库绑定、路径和会话可指向其他资源。此适配器只迁移独立的分组与卡片。
 * 分组 ID 也用于限定生成目录，拒绝重名、越界与未声明的组。 */
enum { COMPAT_ORIGINAL_GROUPS=128 };
static int compat_original_board(J *obj,struct compat_retained_path *groups){
 J *version=get(obj,"version"),*list=get(obj,"groups"),*cards=get(obj,"cards");
 int count=4;
 if(!json_object_is_type(version,json_type_int)||json_object_get_int64(version)!=1||
    !compat_original_optional(obj,"repoHistory",json_type_array,&count)||
    json_object_object_length(obj)!=count||!compat_original_empty(obj,"sessions")||
    !json_object_is_type(list,json_type_array)||json_object_array_length(list)>COMPAT_ORIGINAL_GROUPS||
    !json_object_is_type(cards,json_type_array)||json_object_array_length(cards)>4096)return 0;
 static const struct compat_retained_path empty[]={{NULL,NULL}},
   group[]={{"repos",empty},{"AGENTS.md",NULL},{NULL,NULL}};
 J *ids=json_object_new_object();
 int ok=ids!=NULL;
 for(size_t i=0;ok&&i<json_object_array_length(list);i++){
  J *g=json_object_array_get_idx(list,i),*statuses=get(g,"statuses");
  const char *key=str(g,"id");
  int fields=7;
  ok=compat_original_key(key,'g')&&!get(ids,key)&&str(g,"name")&&str(g,"updatedAt")&&
     compat_original_optional(g,"archivedAt",json_type_string,&fields)&&
     json_object_is_type(get(g,"collapsed"),json_type_boolean)&&json_object_object_length(g)==fields&&
     compat_original_empty(g,"repos")&&compat_original_empty(g,"links")&&
     json_object_is_type(statuses,json_type_array)&&json_object_array_length(statuses)<=128;
  if(!ok)break;
  groups[i]=(struct compat_retained_path){key,group};
  J *columns=json_object_new_object();
  ok=put(ids,key,columns);
  for(size_t j=0;ok&&j<json_object_array_length(statuses);j++){
   J *col=json_object_array_get_idx(statuses,j);
   const char *id0=str(col,"id");
   ok=id0&&*id0&&strlen(id0)<=128&&str(col,"name")&&json_object_object_length(col)==2&&
      !get(columns,id0)&&put(columns,id0,json_object_new_boolean(1));
  }
 }
 for(size_t i=0;ok&&i<json_object_array_length(cards);i++){
  J *card=json_object_array_get_idx(cards,i);
  const char *key=str(card,"id"),*gid=str(card,"g"),*column=str(card,"col");
  ok=compat_original_key(key,'c')&&!get(ids,key)&&compat_original_key(gid,'g')&&column&&get(get(ids,gid),column)&&
     compat_original_card(card)&&put(ids,key,json_object_new_boolean(1));
 }
 json_object_put(ids);
 return ok;
}

static int compat_original_events(const char *bytes,size_t length){
 /* 事件只供插件回读，不可被当作指令。行末未写全时拒绝发布。 */
 while(length){
  const char *end=memchr(bytes,'\n',length);
  if(!end)return 0;
  size_t n=(size_t)(end-bytes);
  J *event=dunlin_json_parse(bytes,n);
  const char *at=str(event,"at"),*actor=str(event,"actor"),*kind=str(event,"kind");
  int fields=3;
  int ok=at&&*at&&actor&&*actor&&kind&&*kind&&
     compat_original_optional(event,"card",json_type_string,&fields)&&
     compat_original_optional(event,"group",json_type_string,&fields)&&
     compat_original_optional(event,"from",json_type_string,&fields)&&
     compat_original_optional(event,"to",json_type_string,&fields)&&json_object_object_length(event)==fields;
  json_object_put(event);
  if(!ok)return 0;
  bytes=end+1;
  length-=n+1;
 }
 return 1;
}

/* 私有源目录里的说明留在原处，候选目录只允许已审核的数据文件。 */
static int compat_original_manager(dc_store *s,int dir,int dest,J *retained,J *files,size_t *total){
 const char *package="dsh-project-manager";
 if(!compat_original_bound(s,package,"0.57.0+dunlin.3","b00e96b23b1dabd3cb1a8c653677385d5fb8c08f5caf54608613c8400c528a51"))return 0;
 struct stat before,after;
 if(fstat(dir,&before))return 0;
 int scan=openat(dir,".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 DIR *entries=scan>=0?fdopendir(scan):NULL;
 if(!entries){if(scan>=0)close(scan);return 0;}
 int ok=1,events=0,found=0;
 while(ok){
  errno=0;
  struct dirent *e=readdir(entries);
  if(!e){ok=errno==0;break;}
  const char *name=e->d_name;
  if(eq(name,".")||eq(name,"..")||(retained&&eq(name,"hub")))continue;
  if(eq(name,"board.json"))found=1;
  else if(eq(name,"events.jsonl"))events=1;
  else ok=0;
 }
 closedir(entries);
 if(!ok||!found)return 0;
 int to=-1;
 if(dest>=0){
  if(mkdirat(dest,package,0700))return 0;
  to=compat_private_directory(dest,package);
  if(to<0)return 0;
 }
 size_t n=0;
 char *bytes=compat_profile_bytes(dir,"board.json",&n,0);
 J *board=bytes?dunlin_json_parse(bytes,n):NULL;
 struct compat_retained_path groups[COMPAT_ORIGINAL_GROUPS+1]={{0}};
 const struct compat_retained_path empty[]={{NULL,NULL}},
    hub[]={{"repos",empty},{"groups",groups},{"AGENTS.md",NULL},{NULL,NULL}};
 size_t reviewed=0;
 ok=board&&compat_original_board(board,groups)&&
    (!retained||compat_retained_dir(dir,"hub",hub,package,retained,&reviewed))&&
    compat_original_save(to,package,"board.json",files,total,bytes,n);
 json_object_put(board);
 free(bytes);
 if(ok&&events){
  bytes=compat_profile_bytes(dir,"events.jsonl",&n,1);
  ok=bytes&&compat_original_events(bytes,n)&&compat_original_save(to,package,"events.jsonl",files,total,bytes,n);
  free(bytes);
 }
 if(to>=0)close(to);
 return ok&&!fstat(dir,&after)&&compat_same_file(&before,&after);
}

static int compat_original_profile(dc_store *s,int data,J *owners,int dest,const dc_hooks *hooks,
                                   J *retained,J *files,size_t *total,int *checked_manager){
 const char *file="catppuccin-state.json",*theme="dsh-catppuccin",*manager="dsh-project-manager";
 struct stat st;
 if(compat_cancelled(hooks))return 0;
 if(!retained&&!get(owners,"profiles")&&(!fstatat(data,"profiles",&st,AT_SYMLINK_NOFOLLOW)||errno!=ENOENT))return 0;
 if(!fstatat(data,file,&st,AT_SYMLINK_NOFOLLOW)){
  if(get(owners,theme)||!compat_original_bound(s,theme,"0.2.6+dunlin.3",
      "a4c91c81784cc94a4a8b7acca948b14bdde6c0e6a8c853d5b468c395893a3e76"))return 0;
  size_t n=0;
  char *bytes=compat_profile_bytes(data,file,&n,0);
  J *config=bytes?dunlin_json_parse(bytes,n):NULL;
  int ok=compat_original_theme(config)&&compat_original_save(dest,theme,file,files,total,bytes,n);
  json_object_put(config);
  free(bytes);
  if(!ok)return 0;
 }else if(errno!=ENOENT)return 0;
 if(compat_cancelled(hooks))return 0;
 if(get(owners,manager))return 1;
 int dir=compat_private_directory(data,manager);
 if(dir<0)return errno==ENOENT;
 int ok;
 if(fstatat(dir,"board.json",&st,AT_SYMLINK_NOFOLLOW)){
  /* 无看板的旧目录仍由原有保留规则核对，不准借此在候选里夹带文件。 */
  ok=retained&&errno==ENOENT;
 }else{
  struct stat first,last;
  ok=!fstat(dir,&first)&&compat_original_manager(s,dir,dest,retained,files,total)&&
     !fstatat(data,manager,&last,AT_SYMLINK_NOFOLLOW)&&compat_same_file(&first,&last);
  *checked_manager=ok;
 }
 close(dir);
 return ok;
}
