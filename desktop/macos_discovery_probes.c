#ifdef __APPLE__
#include "macos_discovery_probes.h"
#include <string.h>
static const char *const os[]={"-productVersion",NULL},*const arch[]={"-m",NULL};
static const char *const version[]={"--version",NULL},*const compose[]={"compose","version",NULL};
static const char *const info[]={"info","--format","{{json .}}",NULL},*const socket_args[]={"-l","@HOST_DOCKER_SOCKET@",NULL};
static const char *const xcode[]={"-version",NULL},*const brew[]={"--prefix",NULL};
static const dc_discovery_probe probes[]={
 {"os.version","/usr/bin/sw_vers",os,"text",2000,0},
 {"arch","/usr/bin/uname",arch,"text",2000,0},
 {"git.version","/Library/Developer/CommandLineTools/usr/bin/git",version,"first-line",3000,0},
 {"python3.version","/Library/Developer/CommandLineTools/usr/bin/python3",version,"first-line",3000,0},
 {"node.version","/opt/homebrew/bin/node",version,"first-line",3000,0},
 {"xcode.version","/usr/bin/xcodebuild",xcode,"text",5000,0},
 {"brew.prefix","/opt/homebrew/bin/brew",brew,"absolute-path",3000,0},
 {"docker.version","/usr/local/bin/docker",version,"first-line",3000,1},
 {"docker.compose","/usr/local/bin/docker",compose,"first-line",3000,1},
 {"docker.info","/usr/local/bin/docker",info,"json",5000,1},
 {"docker.socket","/bin/ls",socket_args,"text",2000,1}
};
const dc_discovery_probe *dc_discovery_probe_table(size_t *n){*n=sizeof probes/sizeof *probes;return probes;}
const dc_discovery_probe *dc_discovery_probe_find(const char *id){size_t n;const dc_discovery_probe *p=dc_discovery_probe_table(&n);for(size_t i=0;id&&i<n;i++)if(!strcmp(id,p[i].id))return p+i;return NULL;}
#endif
