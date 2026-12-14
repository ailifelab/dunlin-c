#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "macos_docker_policy.h"
#include <assert.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>
static void put(int root,const char *text){int fd=openat(root,"compose.yml",O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW,0600);assert(fd>=0);assert(write(fd,text,strlen(text))==(ssize_t)strlen(text));close(fd);}
int main(int argc,char **argv){assert(argc==2);int root=open(argv[1],O_RDONLY|O_DIRECTORY|O_NOFOLLOW);assert(root>=0);const char *error=NULL;
 /* 2026-12-10 S2: name is ignored with a warning, never project authority. */
 const char *good[]={"name: foreign\nservices: {web: {image: alpine}}", "services:\n  web:\n    image: nginx:alpine\n    ports: ['127.0.0.1:18080:80']\n", "services:\n  web:\n    image: alpine\n    volumes: ['./:/workspace:ro']\n", "services:\n  web:\n    image: alpine\n    volumes: [{type: bind, source: ./note.txt, target: /note, read_only: true}]\n", "services:\n  web:\n    image: alpine\n    volumes: ['data:/data']\nvolumes:\n  data: {}\n"};
 const char *bad[]={"services: {web: {image: alpine, privileged: true}}", "services: {web: {image: alpine, pid: host}}", "services: {web: {image: alpine, network_mode: host}}", "services: {web: {image: alpine, cap_add: [SYS_ADMIN]}}", "services: {web: {image: alpine, devices: [/dev/disk0]}}", "services: {web: {image: alpine, user: '0'}}", "services: {web: {image: alpine, user: root}}", "services: {web: {image: alpine, volumes: ['/:/host']}}", "services: {web: {image: alpine, volumes: ['../:/host']}}", "services: {web: {image: alpine, volumes: [{type: bind, source: /etc, target: /host}]}}", "services: {web: {image: alpine, env_file: /etc/hosts}}", "include: /etc/hosts\nservices: {}", "services: {web: {image: '${INJECT}'}}", "services: {web: {image: alpine, container_name: another-users-container}}", "services: {web: {image: alpine}}\nvolumes: {data: {external: true}}", "services: {web: {image: alpine, volumes: ['./link:/outside']}}", "services: {web: {build: /etc}}"};
 for(size_t i=0;i<sizeof good/sizeof *good;i++){put(root,good[i]);struct json_object *plan=dc_docker_compose_plan(root,"compose.yml",&error);if(!plan){fprintf(stderr,"SAFE REJECTED %zu %s\n",i,error);return 1;}if(i==0){struct json_object *warning=NULL;assert(!json_object_object_get_ex(plan,"name",&warning));assert(json_object_object_get_ex(plan,"x-dunlin-warnings",&warning));}printf("ALLOW %zu => %s\n",i,json_object_to_json_string_ext(plan,JSON_C_TO_STRING_PLAIN));json_object_put(plan);}
 assert(symlinkat("/etc",root,"link")==0);
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){put(root,bad[i]);struct json_object *plan=dc_docker_compose_plan(root,"compose.yml",&error);if(plan){fprintf(stderr,"UNSAFE ALLOWED %zu\n",i);return 2;}assert(error&&*error);printf("BLOCK %zu => %s\n",i,error);}
 assert(!dc_docker_action("docker_run")&&!dc_docker_action("docker_exec")&&!dc_docker_action("docker"));assert(dc_docker_action("docker_compose_up")&&dc_docker_effect("docker_compose_up")&&!dc_docker_effect("docker_version"));
 put(root,good[0]);assert(!dc_docker_compose_plan(root,"../outside/compose.yml",&error));assert(!dc_docker_compose_plan(root,"/etc/hosts",&error));assert(!dc_docker_compose_plan(root,"link/hosts",&error));
 unlinkat(root,"link",0);close(root);puts("PASS real no-follow compose/mount validation and narrow Docker allowlist; no Docker daemon used");return 0;}
