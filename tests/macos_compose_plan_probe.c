/* Independent host: real static parser and production project no-follow walker.
 * Never print a resolved plan/env value; only structural test observations. */
#define _DARWIN_C_SOURCE 1
#include "macos_docker_policy.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int main(int argc,char **argv){
 if(argc!=3&&argc!=4)return 2;int root=open(argv[1],O_RDONLY|O_DIRECTORY|O_NOFOLLOW);if(root<0)return 3;
 const char *error=NULL;struct json_object *plan=dc_docker_compose_plan(root,argv[2],&error);close(root);
 if(!plan){printf("REFUSED: %s\n",error?error:"allocation failure");return 1;}
 struct json_object *warnings=NULL;
 if(json_object_object_get_ex(plan,"x-dunlin-warnings",&warnings))printf("WARNINGS: %s\n",json_object_to_json_string(warnings));
 if(argc==4){
  struct json_object *services=NULL,*owned=NULL,*env=NULL,*value=NULL;
  int ok=json_object_object_get_ex(plan,"services",&services)&&json_object_object_get_ex(services,"owned",&owned)&&json_object_object_get_ex(owned,"environment",&env);
  const char *keys[]={"FIXTURE_VALUE","REQUIRED_VALUE","DEFAULT_VALUE"};
  const char *expected[]={"literal$$HOST_ONLY","fixture-required-value","literal-default"};
  for(size_t i=0;ok&&i<3;i++)ok=json_object_object_get_ex(env,keys[i],&value)&&!strcmp(json_object_get_string(value),expected[i]);
  if(!ok){json_object_put(plan);fputs("fixture value fidelity failed\n",stderr);return 4;}
  puts("VERIFIED: exact fixture values and escaped literal dollars");
 }
 puts("ALLOWED: resolved plan; values omitted");json_object_put(plan);return 0;
}
