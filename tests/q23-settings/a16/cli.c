/* 仅调用登记维护函数，不启动命令入口、SSH 或任何模型动作。 */
#define DUNLIN_CLI_DESKTOP_SDK 1
#include "../../../dunlin-command/src/desktop_providers.c"
#include <assert.h>
void verify_cli(dc_store *s,const char *name,int rev,int expected,const char *fragment){
 Json *out=json_object_new_object();
 int code=1;
 const char *error="write failed";
 int ok=cli_remote_settings_write(s,name,rev,NULL,out,&code,&error);
 if(expected){
  assert(!ok&&code==expected&&strstr(error,fragment)&&!strstr(error,"private"));
  assert(json_object_object_length(out)==0);
  printf("PASS Command write rejected %d %s\n",code,error);
 }else{
  assert(ok&&text_is(field(out,"removed"),name)&&json_object_get_int64(field(out,"revision"))==rev);
  printf("PASS Command write removed and read back rev %d\n",rev);
 }
 json_object_put(out);
}
