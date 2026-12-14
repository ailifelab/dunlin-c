#include "../desktop/macos_host_exec.c"
#include <assert.h>
static void project_build(void){
 char dir[]="./compose-risk-XXXXXX";assert(mkdtemp(dir));
 int fd=open(dir,O_RDONLY|O_DIRECTORY);assert(fd>=0);
 int file=openat(fd,"Dockerfile",O_CREAT|O_WRONLY|O_EXCL,0600);assert(file>=0);close(file);
 const char *configs[]={
  "services:\n  owned:\n    build:\n      context: .\n      dockerfile: Dockerfile\n",
  "services:\n  owned:\n    image: shared:latest\n    build:\n      context: .\n      dockerfile: Dockerfile\n",
  "services:\n  owned:\n    build:\n      context: .\n      dockerfile: Dockerfile\n      ssh: default\n"};
 const char *argv[]={"[\"compose\",\"-f\",\"compose.yml\",\"up\",\"-d\",\"--build\",\"owned\"]",
  "[\"compose\",\"up\",\"--build\",\"other\"]","[\"compose\",\"up\",\"--build\",\"--remove-orphans\"]"};
 for(size_t i=0;i<3;i++){
  file=openat(fd,"compose.yml",O_CREAT|O_WRONLY|O_TRUNC,0600);assert(file>=0);
  assert(write(file,configs[i],strlen(configs[i]))==(ssize_t)strlen(configs[i]));close(file);
  if(i==0){
   const char *why=NULL;
   J *args=json_tokener_parse("[\"compose\",\"rm\",\"owned\"]");
   J *plan=dc_host_action_plan(fd,"/usr/local/bin/docker",args,&why);
   assert(!plan&&why&&strstr(why,"dunlin-project")&&strstr(why,"FULL_CONTAINER_ID"));
   json_object_put(args);
  }
  for(size_t j=0;j<3;j++){
   const char *why=NULL;J *args=json_tokener_parse(argv[j]);
   J *plan=dc_host_action_plan(fd,"/usr/local/bin/docker",args,&why);json_object_put(args);assert(plan);
   J *r=json_tokener_parse("{\"identity\":{\"path\":\"/usr/local/bin/docker\",\"resolvedProgram\":\"/fixture/docker\"}}");
   json_object_object_add(r,"plan",plan);
   assert(host_scoped(r)==(i==0&&j==0));assert(!host_readonly(r));
   text(r,"dockerHost","tcp://other");assert(!host_scoped(r));json_object_put(r);
  }
 }
 unlinkat(fd,"compose.yml",0);unlinkat(fd,"Dockerfile",0);close(fd);assert(!rmdir(dir));
}
int main(void){
 project_build();
 const char *cases[]={"[\"ps\",\"-a\"]","[\"container\",\"ls\",\"--all\"]","[\"image\",\"ls\"]","[\"volume\",\"ls\"]","[\"ps\",\"-aq\"]","[\"system\",\"df\"]","[\"compose\",\"ps\",\"-a\"]",
 "[\"ps\",\"--format\",\"arbitrary\"]","[\"volume\",\"rm\",\"name\"]","[\"container\",\"prune\"]","[\"compose\",\"down\"]","[\"system\",\"prune\"]","[\"compose\",\"logs\",\"--follow\"]"};
 int ok=1;
 for(size_t i=0;i<sizeof cases/sizeof *cases;i++){
  J *r=json_tokener_parse("{\"identity\":{\"path\":\"/usr/local/bin/docker\",\"resolvedProgram\":\"/fixture/docker\"},\"plan\":{\"compose\":{}}}");
  json_object_object_add(get(r,"plan"),"argv",json_tokener_parse(cases[i]));
  int read=host_readonly(r);printf("read=%d %s\n",read,cases[i]);ok&=read==(i<7);
  text(get(r,"identity"),"path","/untrusted/docker");assert(!host_readonly(r));json_object_put(r);
 }
 J *req=json_tokener_parse("{\"identity\":{\"path\":\"/usr/local/bin/docker\",\"resolvedProgram\":\"/fixture/docker\"},\"plan\":{\"compose\":{\"services\":{\"web\":{\"image\":\"ubuntu:24.04\"}}},\"argv\":[\"compose\",\"down\"]}}");
 assert(host_scoped(req));text(req,"dockerHost","tcp://other");assert(!host_scoped(req));json_object_object_del(req,"dockerHost");
 json_object_array_add(get(get(req,"plan"),"argv"),json_object_new_string("--volumes"));assert(!host_scoped(req));
 json_object_object_add(get(req,"plan"),"argv",json_tokener_parse("[\"system\",\"prune\"]"));assert(!host_scoped(req));
 J *plan=get(req,"plan"),*body=get(plan,"compose"),*services=get(body,"services");
 J *web=get(services,"web");
 json_object_object_del(web,"image");
 json_object_object_add(web,"build",json_tokener_parse("{\"context\":\"/bound\",\"dockerfile\":\"/bound/Dockerfile\"}"));
 const char *commands[]={"[\"compose\",\"stop\",\"web\"]","[\"compose\",\"stop\"]",
   "[\"compose\",\"stop\",\"another\"]","[\"compose\",\"stop\",\"--timeout\",\"10\"]",
   "[\"compose\",\"stop\",\"web\",\"another\"]","[\"compose\",\"down\"]","[\"compose\",\"up\",\"-d\"]"};
 for(size_t i=0;i<sizeof commands/sizeof *commands;i++){
  json_object_object_add(plan,"argv",json_tokener_parse(commands[i]));
  assert(!host_readonly(req));assert(host_scoped(req)==(i<2));
 }
 json_object_object_add(plan,"argv",json_tokener_parse(commands[0]));
 text(req,"dockerHost","tcp://other");assert(!host_scoped(req));json_object_object_del(req,"dockerHost");
 const char *keys[]={"container_name","provider","pre_stop"};
 for(size_t i=0;i<sizeof keys/sizeof *keys;i++){
  text(web,keys[i],"other");assert(!host_scoped(req));json_object_object_del(web,keys[i]);
 }
 const char *queries[]={
  "[\"compose\",\"ps\",\"--all\",\"--no-trunc\",\"--format\",\"json\"]",
  "[\"compose\",\"ps\",\"--format=json\",\"-a\"]",
  "[\"compose\",\"ps\",\"-aq\",\"--no-trunc\"]",
  "[\"compose\",\"ps\",\"--all\",\"--format\",\"{{.Name}}\"]",
  "[\"compose\",\"ps\",\"--no-trunc\",\"--force\"]",
  "[\"compose\",\"ps\",\"--format\"]",
  "[\"compose\",\"ps\",\"-a\",\"--all\"]"};
 for(size_t i=0;i<sizeof queries/sizeof *queries;i++){
  json_object_object_add(plan,"argv",json_tokener_parse(queries[i]));
  assert(host_readonly(req)==(i<3));
 }
 // A readonly project filter must match this exact workspace.
 json_object_object_del(plan,"compose");
 json_object_object_add(req,"device",json_object_new_int(123));
 json_object_object_add(req,"inode",json_object_new_int(456));
 char digest[65],query[180];dc_sha256("123:456",7,digest);
 snprintf(query,sizeof query,"[\"ps\",\"-a\",\"--filter\",\"label=com.docker.compose.project=dunlin-%.32s\"]",digest);
 json_object_object_add(plan,"argv",json_tokener_parse(query));
 assert(host_readonly(req)&&!host_scoped(req));
 json_object_object_add(req,"inode",json_object_new_int(457));assert(!host_readonly(req));
 json_object_object_add(req,"inode",json_object_new_int(456));
 json_object_array_add(get(plan,"argv"),json_object_new_string("--force"));assert(!host_readonly(req));
 const char *networks[]={"default","test-net","", "default.*","default/other"};
 for(size_t i=0;i<sizeof networks/sizeof *networks;i++){
  snprintf(query,sizeof query,"[\"network\",\"ls\",\"--filter\",\"name=dunlin-%.32s_%s\"]",digest,networks[i]);
  json_object_object_add(plan,"argv",json_tokener_parse(query));
  assert(host_readonly(req)==(i<2));
  text(req,"dockerHost","tcp://other");assert(!host_readonly(req));json_object_object_del(req,"dockerHost");
  json_object_object_add(req,"inode",json_object_new_int(457));assert(!host_readonly(req));
  json_object_object_add(req,"inode",json_object_new_int(456));
  json_object_array_add(get(plan,"argv"),json_object_new_string("--force"));assert(!host_readonly(req));
 }
 const char *image_queries[]={
  "[\"image\",\"ls\",\"dunlin-%.32s-owned\"]",
  "[\"images\",\"dunlin-%.32s-owned:latest\"]",
  "[\"image\",\"ls\",\"dunlin-%.32s-*\"]",
  "[\"image\",\"rm\",\"dunlin-%.32s-owned\"]",
  "[\"image\",\"ls\",\"dunlin-%.32s-owned\",\"--force\"]"};
 for(size_t i=0;i<sizeof image_queries/sizeof *image_queries;i++){
  snprintf(query,sizeof query,image_queries[i],digest);
  json_object_object_add(plan,"argv",json_tokener_parse(query));
  assert(host_readonly(req)==(i<2));
  text(req,"dockerHost","tcp://other");assert(!host_readonly(req));json_object_object_del(req,"dockerHost");
  json_object_object_add(req,"inode",json_object_new_int(457));assert(!host_readonly(req));
  json_object_object_add(req,"inode",json_object_new_int(456));
 }
 const char *bases[]={"ubuntu:24.04","alpine","ubuntu:*","--help","ubuntu:1/other","bad value","ubuntu:"};
 for(size_t i=0;i<sizeof bases/sizeof *bases;i++){
  snprintf(query,sizeof query,"[\"images\",\"%s\"]",bases[i]);
  json_object_object_add(plan,"argv",json_tokener_parse(query));
  assert(host_readonly(req)==(i<2));
  text(req,"dockerHost","tcp://other");assert(!host_readonly(req));json_object_object_del(req,"dockerHost");
 }
 const char *metadata[]={
  "[\"images\",\"--format\",\"{{.Repository}} {{.ID}} {{.Tag}}\"]",
  "[\"inspect\",\"-f\",\"{{.Id}}\",\"2b9196f346b1\"]",
  "[\"image\",\"inspect\",\"--format\",\"{{.Id}}\",\"ubuntu:24.04\"]",
  "[\"inspect\",\"-f\",\"{{.Config.Env}}\",\"2b9196f346b1\"]",
  "[\"inspect\",\"-f\",\"{{.Id}}\",\"--help\"]",
  "[\"images\",\"--format\",\"{{.Repository}} {{.Labels}}\"]",
  "[\"images\",\"--format\",\"{{.ID}}\",\"--force\"]"};
 for(size_t i=0;i<sizeof metadata/sizeof *metadata;i++){
  json_object_object_add(plan,"argv",json_tokener_parse(metadata[i]));
  assert(host_readonly(req)==(i<3));
  text(req,"dockerHost","tcp://other");assert(!host_readonly(req));json_object_object_del(req,"dockerHost");
 }
 const char *formats[]={
  "[\"image\",\"ls\",\"ubuntu:24.04\",\"--no-trunc\",\"--format\",\"{{.Repository}}:{{.Tag}} {{.ID}}\"]",
  "[\"images\",\"--format={{.ID}} {{.Repository}}\",\"--no-trunc\",\"ubuntu\"]",
  "[\"images\",\"--format\",\"{{.Labels}}\",\"ubuntu\"]",
  "[\"images\",\"--format\",\"{{.ID}}\",\"ubuntu\",\"alpine\"]",
  "[\"images\",\"--no-trunc\",\"--no-trunc\"]",
  "[\"images\",\"--no-trunc\",\"ubuntu:*\"]"};
 for(size_t i=0;i<sizeof formats/sizeof *formats;i++){
  json_object_object_add(plan,"argv",json_tokener_parse(formats[i]));
  assert(host_readonly(req)==(i<2));
  text(req,"dockerHost","tcp://other");assert(!host_readonly(req));json_object_object_del(req,"dockerHost");
 }
 J *bad=json_tokener_parse("{\"program\":\"/usr/local/bin/docker\",\"argv\":[\"ps\"],\"timeout_ms\":120000}");
 const char *why=NULL;dc_host_exec_run run={0};
 assert(!prepare(&run,bad,&why)&&strstr(why,"timeout_ms")&&strstr(why,"docker.version"));
 json_object_put(bad);
 json_object_put(req);puts("PASS broker scope");
 return !ok;
}
