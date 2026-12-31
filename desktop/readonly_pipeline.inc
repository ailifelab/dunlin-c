/* macOS bounded read observations. No shell/source text is executed. Fixed
 * system probes may use the existing sandboxed private probe runner. All
 * stages are validated before touching the filesystem.
 * The byte/window ceiling and cancellation apply to the entire observation. */
typedef struct {
 char *data;
 size_t size,capacity;
 int truncated,exit_code,snapshot;
 const char *failure;
 /* 只标记未变换的单文件内容，不能把管道输出或截断前缀当作文件版本。 */
 int single_stage;
 char sha256[65];
} readonly_bytes;
static void readonly_append(readonly_bytes *b,const char *s,size_t n){
 size_t room=b->capacity-b->size;if(n>room){n=room;b->truncated=1;}
 memcpy(b->data+b->size,s,n);b->size+=n;b->data[b->size]=0;
}
static int readonly_interrupted(const ah_hooks *h,uint64_t start,unsigned timeout){
 return h&&h->cancelled&&h->cancelled(h->user)?AH_CANCELLED:
  timeout&&ah_os_now_ms(NULL)-start>=timeout?AH_TIMEOUT:AH_DONE;
}
/* Pin every component. A changed symlink between admission and execution is
 * rejected; realpath at admission alone is not an execution-time path guard. */
/* HOME is not an authorization to inspect another app identity. The host
 * injects the current data root; non-local roots are catalog/Identities/id.
 * Explicitly bound project paths retain their existing user-selected scope. */
static int readonly_inside(const char *path,const char *root){
 size_t n=strlen(root);return !strncasecmp(path,root,n)&&(!path[n]||path[n]=='/');
}
static int readonly_private_path(const files *s,const char *path){
 if(readonly_inside(path,s->bound_read_path)||!s->private_scope_configured)return 0;
 char root[PATH_MAX];
 if(!s->data_directory||!realpath(s->data_directory,root))return 1;
 char *id=strrchr(root,'/');
 if(id&&id[1]&&strlen(id+1)<=64&&strspn(id+1,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==strlen(id+1)){
  char *parent=id;while(parent>root&&parent[-1]!='/')parent--;
  if((size_t)(id-parent)==10&&!strncasecmp(parent,"Identities",10)){
   if(parent==root+1)root[1]=0;else parent[-1]=0;
  }
 }
 return readonly_inside(path,root);
}
static int readonly_open(const files *s,const char *path,int directory){
 if(!path||path[0]!='/'||credential_path(path)||readonly_private_path(s,path))return -1;
 size_t root=s->bound_read_path?strlen(s->bound_read_path):0;
 int bound=root&&!strncmp(path,s->bound_read_path,root)&&(!path[root]||path[root]=='/');
 int parent=bound?dup(s->root):open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC);char copy[PATH_MAX];
 const char *relative=bound?path+root:path+1;if(*relative=='/')relative++;
 if(strlen(relative)>=sizeof copy){if(parent>=0)close(parent);return -1;}
 snprintf(copy,sizeof copy,"%s",relative);char *at=copy;
 if(!*at)return directory?parent:(close(parent),-1);
 while(parent>=0&&*at){
  char *slash=strchr(at,'/');if(slash)*slash=0;
  if(!*at||!strcmp(at,".")||!strcmp(at,"..")){close(parent);return -1;}
  int next=openat(parent,at,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK|((slash||directory)?O_DIRECTORY:0));
  close(parent);parent=next;if(!slash)break;at=slash+1;
 }
 struct stat st;
 if(parent>=0&&(fstat(parent,&st)||(directory?!S_ISDIR(st.st_mode):!S_ISREG(st.st_mode)))){close(parent);return -1;}
 return parent;
}
#include "macos_readonly_process.inc"
/* 只用固定系统程序的等待结果判断，绝不从输出、模型声明或沙箱脚本文本推断。
 * 退出码 2、未读完、其他程序和未知执行状态都不能说明没有匹配。 */
static int readonly_grep_miss(J *words,const readonly_bytes *bytes){
 return bytes->exit_code==1&&!bytes->snapshot&&!strcmp(probe_arg(words,0),"/usr/bin/grep");
}
static ah_status readonly_search_outcome(const files *s,const readonly_bytes *bytes,J *receipt,int miss){
 if(!bytes->exit_code)return AH_DONE;
 if(!miss||bytes->truncated||!s->search_outcomes)return AH_EXEC_FAILED;
 J *matched=json_object_new_boolean(0);
 if(!matched||json_object_object_add(receipt,"matched",matched)){
  json_object_put(matched);return AH_FAILED;
 }
 return AH_TOOL_SEARCH_MISS;
}
static J *workspace_readonly_plan(const files *s,const char *name,J *args){
 if(!s->protect_credentials||!s->bound_read_path)return NULL;
 J *plan=dc_macos_readonly_plan(name,args,s->bound_read_path,getenv("HOME"));
 if(!plan)return NULL;
 J *first=json_object_array_get_idx(plan,0);
 for(size_t i=1;i<json_object_array_length(first);i++)if(credential_path(probe_arg(first,i))||(probe_arg(first,i)[0]=='/'&&readonly_private_path(s,probe_arg(first,i)))){json_object_put(plan);return NULL;}
 return plan;
}
static ah_status workspace_readonly_result_mode(files *s,J *plan,const ah_hooks *hooks,size_t cap,unsigned timeout,char **out,int sandbox_only){
 if(cap<512||cap>16*1024*1024)return result(out,AH_BUDGET,"No budget for bounded read observation");
 /* Output and input are different windows. Read a complete bounded file before
  * tail/wc/sort; applying them to an output-cropped prefix invents a result.
  * The 4 MiB input ceiling matches the existing project file-read boundary. */
 size_t overhead=256,output_capacity=(cap-overhead)/6;
 size_t stages=json_object_array_length(plan);
 readonly_bytes bytes={.capacity=stages>1?4*1024*1024:output_capacity,.single_stage=stages==1};
 bytes.data=calloc(bytes.capacity+1,1);if(!bytes.data)return AH_FAILED;
 uint64_t start=ah_os_now_ms(NULL);
 ah_status status=readonly_interrupted(hooks,start,timeout);
 if(status==AH_DONE)status=readonly_process(s,json_object_array_get_idx(plan,0),hooks,start,timeout,&bytes,NULL,sandbox_only);
 for(size_t i=1;status==AH_DONE&&i<stages;i++){
  if(bytes.truncated){free(bytes.data);return result(out,AH_BUDGET,"Read pipeline input exceeds its byte window; use paged file tools for a complete result");}
  if(memchr(bytes.data,0,bytes.size)||!ah_utf8_text(bytes.data,bytes.size)){free(bytes.data);return result(out,AH_READ_FAILED,"Read pipeline input is not UTF-8 text");}
  readonly_bytes input=bytes;
  bytes=(readonly_bytes){.capacity=input.capacity,.data=calloc(input.capacity+1,1),.snapshot=input.snapshot};
  if(!bytes.data){free(input.data);return AH_FAILED;}
  status=readonly_process(s,json_object_array_get_idx(plan,i),hooks,start,timeout,&bytes,&input,sandbox_only);
  free(input.data);
 }
 if(status==AH_DONE)status=readonly_interrupted(hooks,start,timeout);
 if(status!=AH_DONE){free(bytes.data);return result(out,status,bytes.failure?bytes.failure:"Bounded read observation did not complete");}
 size_t original_size=bytes.size;
 if(bytes.size>output_capacity){
  size_t length=output_capacity;
  while(length&&((unsigned char)bytes.data[length]&0xc0)==0x80)length--;
  bytes.size=length;bytes.data[length]=0;bytes.truncated=1;
 }
 if(bytes.truncated&&bytes.size){
  size_t at=bytes.size-1;while(at&&((unsigned char)bytes.data[at]&0xc0)==0x80)at--;
  unsigned char lead=(unsigned char)bytes.data[at];size_t width=lead<0x80?1:lead>=0xc2&&lead<=0xdf?2:lead>=0xe0&&lead<=0xef?3:lead>=0xf0&&lead<=0xf4?4:0;
  if(width&&bytes.size-at<width){bytes.size=at;bytes.data[at]=0;}
 }
 if(memchr(bytes.data,0,bytes.size)||!ah_utf8_text(bytes.data,bytes.size)){free(bytes.data);return result(out,AH_READ_FAILED,"Read observation is not UTF-8 text");}
 J *receipt=json_object_new_object();
 if(!receipt){free(bytes.data);return AH_FAILED;}
 ah_status outcome=readonly_search_outcome(s,&bytes,receipt,
  stages==1&&!sandbox_only&&readonly_grep_miss(json_object_array_get_idx(plan,0),&bytes));
 json_object_object_add(receipt,"output",json_object_new_string_len(bytes.data,(int)bytes.size));
 json_object_object_add(receipt,"outputLimitReached",json_object_new_boolean(bytes.truncated));
 if(bytes.sha256[0]){
  json_object_object_add(receipt,"sha256",json_object_new_string(bytes.sha256));
  json_object_object_add(receipt,"fileBytes",json_object_new_int64((int64_t)original_size));
 }
 json_object_object_add(receipt,"effectApplied",json_object_new_boolean(0));
 if(bytes.snapshot)json_object_object_add(receipt,"inputSnapshot",json_object_new_boolean(1));
 json_object_object_add(receipt,"execution",json_object_new_string("bounded_read_observation"));
 json_object_object_add(receipt,"exit_code",json_object_new_int(bytes.exit_code));
 const char *encoded=json_object_to_json_string_ext(receipt,JSON_C_TO_STRING_PLAIN);
 status=encoded&&strlen(encoded)<=cap?result(out,outcome,encoded):result(out,AH_BUDGET,"Read observation exceeds output budget");
 json_object_put(receipt);free(bytes.data);return status;
}

static ah_status workspace_readonly_result(files *s,J *p,const ah_hooks *h,size_t cap,unsigned timeout,char **out){return workspace_readonly_result_mode(s,p,h,cap,timeout,out,0);}
