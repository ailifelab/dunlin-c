/* Reuse only host declarations/helpers; this entry exercises real timeout/cold recovery. */
#define main long_command_entry
#include "macos_timeout_native.c"
#undef main
static int approve_short(void *raw,const char *tool,const char *arguments){
 host *h=raw;h->approvals++;
 json_object *args=json_tokener_parse(arguments),*exe=NULL,*argv=NULL,*timeout=NULL;
 int ok=args&&!strcmp(tool,"exec")&&json_object_object_length(args)==3&&
  json_object_object_get_ex(args,"executable",&exe)&&!strcmp(json_object_get_string(exe),"/bin/sleep")&&
  json_object_object_get_ex(args,"argv",&argv)&&json_object_array_length(argv)==1&&
  !strcmp(json_object_get_string(json_object_array_get_idx(argv,0)),"300")&&
  json_object_object_get_ex(args,"timeout_ms",&timeout)&&json_object_get_int(timeout)==1000;
 printf("FIXED_SHORT_WINDOW_APPROVAL %d\n",ok);fflush(stdout);json_object_put(args);return ok;
}
int main(int argc,char **argv){
 CHECK(argc==4);dc_store *s=dc_open(argv[1]);CHECK(s);CHECK(dc_add_chat(s,"owned","Timeout effect",argv[2]));
 char settings[1024];snprintf(settings,sizeof settings,"{\"base_url\":\"http://127.0.0.1:%s/v1\",\"model\":\"owned-timeout-peer\",\"protocol\":\"chat\",\"stream\":false,\"desktop_auth\":\"none\",\"desktop_tools\":\"ask\",\"task_timeout_ms\":0,\"max_tokens\":256}",argv[3]);
 host h={.started=seconds()};dc_hooks hooks={.user=&h,.approve=approve_short};int committed=0;
 char *raw=dc_run_message_with_secret(s,"owned",settings,"owned",&hooks,NULL,NULL,&committed);
 CHECK(raw);printf("REAL_TIMEOUT seconds=%.3f %s\n",seconds()-h.started,raw);fflush(stdout);
 json_object *row=json_tokener_parse(raw),*status=NULL;CHECK(row&&json_object_object_get_ex(row,"status",&status));
 CHECK(!strcmp(json_object_get_string(status),"unknown")&&h.approvals==1&&committed);json_object_put(row);dc_free(raw);dc_close(s);
 s=dc_open(argv[1]);CHECK(s);
 raw=dc_run_message_with_secret(s,"owned",settings,NULL,&hooks,NULL,NULL,&committed);
 CHECK(raw);printf("COLD_RECOVERY %s\n",raw);row=json_tokener_parse(raw);CHECK(row&&json_object_object_get_ex(row,"status",&status));
 CHECK(!strcmp(json_object_get_string(status),"unknown")&&h.approvals==1);
 json_object_put(row);dc_free(raw);dc_close(s);
 puts("PASS actual signed helper timeout remains unknown and cold resume does not approve/dispatch/replay");return 0;
}
