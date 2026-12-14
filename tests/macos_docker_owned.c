#include "../desktop/macos_host_exec.c"
#include <assert.h>
#define ID "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
static void test(int fd,const char *json,int kind){
 const char *error=NULL;
 J *a=json_tokener_parse(json);
 J *plan=dc_host_action_plan(fd,"/usr/local/bin/docker",a,&error);
 json_object_put(a);
 if(!kind){assert(!plan);return;}
 assert(plan);
 if(kind==1||kind==2)assert(!dc_host_raw_container_cleanup(plan));
 J *req=json_tokener_parse("{\"identity\":{\"path\":\"/usr/local/bin/docker\",\"resolvedProgram\":\"/fixture/docker\"}}");
 json_object_object_add(req,"plan",plan);
 printf("readonly=%d scoped=%d %s\n",host_readonly(req),host_scoped(req),json);
 assert(host_readonly(req)==(kind==1));
 assert(host_scoped(req)==(kind==2));
 text(req,"dockerHost","tcp://other");
 assert(!host_scoped(req)&&!host_readonly(req));
 json_object_put(req);
}
int main(void){
 int fd=open(".",O_RDONLY|O_DIRECTORY);assert(fd>=0);
 setbuf(stdout,NULL);
 test(fd,"[\"dunlin-project\",\"rm\",\"" ID "\"]",2);
 test(fd,"[\"dunlin-project\",\"rmi\",\"sha256:" ID "\"]",2);
 test(fd,"[\"dunlin-project\",\"containers\"]",1);
 test(fd,"[\"dunlin-project\",\"images\"]",1);
 test(fd,"[\"dunlin-project\",\"rm\",\"short\"]",0);
 test(fd,"[\"dunlin-project\",\"rm\",\"" ID "\",\"--force\"]",0);
 test(fd,"[\"dunlin-project\",\"rmi\",\"repo:latest\"]",0);
 test(fd,"[\"dunlin-project\",\"rm\",\"" ID "\",\"" ID "\"]",0);
 test(fd,"[\"dunlin-project\",\"prune\"]",0);
 test(fd,"[\"dunlin-project\",\"images\",\"--all\"]",0);
 test(fd,"[\"container\",\"rm\",\"-f\",\"" ID "\"]",3);
 test(fd,"[\"image\",\"prune\"]",3);
 const char *raw[]={"[\"image\",\"prune\"]","[\"rm\",\"x\"]","[\"container\",\"rm\",\"-f\",\"x\"]",
    "[\"container\",\"remove\",\"x\"]","[\"container\",\"prune\"]","[\"system\",\"prune\"]"};
 for(size_t i=0;i<sizeof raw/sizeof *raw;i++){
  J *a=json_tokener_parse(raw[i]);const char *reason=NULL;
  J *plan=dc_host_action_plan(fd,"/usr/local/bin/docker",a,&reason);
  assert(plan&&dc_host_raw_container_cleanup(plan));json_object_put(plan);json_object_put(a);
 }
 close(fd);puts("PASS project cleanup classification");
}
