/* macOS v2 hard refusals. The portable/Windows policy remains byte-identical.
 * Tokenize command positions; text printed/read by a safe command is not an
 * executable action. This is early admission, never an interpreter sandbox. */
#include <stdlib.h>
#include <limits.h>
#include <strings.h>
static const char *mac_destroy_base(const char *s){const char *p=strrchr(s,'/');return p?p+1:s;}
static int mac_destroy_protected(const char *value,const char *workspace,int remote){
 const char *p=!strncmp(value,"of=",3)?value+3:value;
 if(!strcasecmp(p,"/Users")||!strcmp(p,"~/")||!strcmp(p,"$HOME/")||!strcmp(p,"${HOME}/")||!strcmp(p,"$HOME/*")||!strcmp(p,"${HOME}/*")||!strcmp(p,"/")||!strcmp(p,"/*")||!strcmp(p,"/**")||!strcmp(p,"~")||!strcmp(p,"$HOME")||!strcmp(p,"${HOME}"))return 1;
 const char *home=remote?NULL:getenv("HOME");if(home&&(!strcmp(p,home)||(!strncmp(p,home,strlen(home))&&!strcmp(p+strlen(home),"/*"))))return 1;
 if(workspace&&(!strcmp(p,workspace)||(!strncmp(p,workspace,strlen(workspace))&&!strcmp(p+strlen(workspace),"/*"))))return 1;
 const char *roots[]={"/share","/etc","/usr","/bin","/sbin","/System","/Library","/Applications","/boot","/dev","/private/etc"};
 for(size_t i=0;i<sizeof roots/sizeof *roots;i++){size_t n=strlen(roots[i]);if(!strncasecmp(p,roots[i],n)&&(!p[n]||p[n]=='/'))return 1;}
 if(remote&&!strncmp(p,"/home/",6)&&p[6]){
  const char *end=strchr(p+6,'/');if(!end||!end[1]||!strcmp(end,"/*"))return 1;
 }
 if(remote&&(!strcmp(p,"/home")||!strcmp(p,"/root")||!strcmp(p,"/root/*")))return 1;
 if(!strncasecmp(p,"/Users/",7)&&p[7]){const char *end=strchr(p+7,'/');if(!end||!end[1]||!strcmp(end,"/*"))return 1;}
 char resolved[PATH_MAX];
 if(!remote&&p[0]=='/'&&realpath(p,resolved)&&strcmp(p,resolved))return mac_destroy_protected(resolved,workspace,remote);
 return 0;
}
static int mac_destroy_action(char **a,size_t n,const char *workspace,int remote,unsigned depth);
/* 复用实际分词边界。附加风险检查只用于审批，不能覆盖硬拒绝。 */
typedef int (*mac_action_check)(char **,size_t,const char *,int,unsigned);
static int mac_scan_shell(const char *source,const char *workspace,int remote,unsigned depth,mac_action_check check){
 if(!source||depth>4)return 1;size_t size=strlen(source);if(size>65536)return 1;
 size_t capacity=size/2+2;char *copy=malloc(size+1);char **a=calloc(capacity,sizeof *a);if(!copy||!a){free(copy);free(a);return 1;}size_t n=0,used=0;char quote=0;int word=0,blocked=0,redirect=0;
 for(size_t i=0;i<=size;i++){
  char c=source[i];
  if(c=='\\'&&quote!='\''&&source[i+1]){if(!word){if(n==capacity){blocked=1;break;}a[n++]=copy+used;word=1;}copy[used++]=source[++i];continue;}
  if(c=='\''||c=='"'){if(!quote){quote=c;if(!word){if(n==capacity){blocked=1;break;}a[n++]=copy+used;word=1;}continue;}if(quote==c){quote=0;continue;}}
  int separator=!quote&&(c==';'||c=='|'||c=='&'||c=='\n'||c=='('||c==')');
  if(!c||(!quote&&(isspace((unsigned char)c)||separator||c=='>'||c=='<'))){
   if(word){copy[used++]=0;word=0;
    if(redirect&&n&&(!strncmp(a[n-1],"/dev/disk",9)||!strncmp(a[n-1],"/dev/rdisk",10)))blocked=1;
    redirect=0;
   }
   if(separator||!c){if(n&&check(a,n,workspace,remote,depth))blocked=1;n=0;}
   if(c=='>')redirect=1;
   if(!c)break;continue;
  }
  if(!word){if(n==capacity){blocked=1;break;}a[n++]=copy+used;word=1;}
  copy[used++]=c;
 }
 free(copy);free(a);return blocked;
}
static int mac_destroy_shell(const char *source,const char *workspace,int remote,unsigned depth){
 return mac_scan_shell(source,workspace,remote,depth,mac_destroy_action);
}
static int mac_destroy_action(char **a,size_t n,const char *workspace,int remote,unsigned depth){
 if(!n)return 0;
 if(depth>8)return 1;
 /* 控制流关键字后仍是命令位置，不能吞掉分支和循环体开头的硬拒绝。 */
 if(n>1&&(!strcmp(a[0],"if")||!strcmp(a[0],"then")||!strcmp(a[0],"else")||
    !strcmp(a[0],"elif")||!strcmp(a[0],"while")||!strcmp(a[0],"until")||
    !strcmp(a[0],"do")||!strcmp(a[0],"{")||!strcmp(a[0],"!")))
  return mac_destroy_action(a+1,n-1,workspace,remote,depth+1);
 if(strchr(a[0],'=')&&n>1)return mac_destroy_action(a+1,n-1,workspace,remote,depth+1);
 const char *base=mac_destroy_base(a[0]);
 /* 本机 Docker 必须经过签名代理，远端 Docker 则由已登记的 SSH 目标执行。 */
 if((!remote&&!strcasecmp(base,"docker"))||!strcasecmp(base,"sudo")||!strcasecmp(base,"systemsetup")||!strcasecmp(base,"kextload")||!strcasecmp(base,"kextunload"))return 1;
 if(!strncasecmp(base,"mkfs",4)||!strncasecmp(base,"newfs",5)||!strcasecmp(base,"wipefs")||!strcasecmp(base,"diskpart")||!strcasecmp(base,"clear-disk")||!strcasecmp(base,"format-volume"))return 1;
 if(!strcasecmp(base,"diskutil"))for(size_t i=1;i<n;i++)if(!strcasecmp(a[i],"eraseDisk")||!strcasecmp(a[i],"eraseVolume")||!strcasecmp(a[i],"partitionDisk")||!strcasecmp(a[i],"zeroDisk"))return 1;
 if(!strcasecmp(base,"csrutil"))for(size_t i=1;i<n;i++)if(!strcasecmp(a[i],"disable"))return 1;
 if(!strcasecmp(base,"spctl"))for(size_t i=1;i<n;i++)if(!strcmp(a[i],"--master-disable")||!strcmp(a[i],"--global-disable"))return 1;
 if(!strcasecmp(base,"nvram"))for(size_t i=1;i<n;i++)if(strchr(a[i],'=')||!strcmp(a[i],"-c")||!strcmp(a[i],"-d")||!strcmp(a[i],"-f"))return 1;
 if(!strcasecmp(base,"tccutil")&&n>1&&!strcasecmp(a[1],"reset"))return 1;
 if(!strcasecmp(base,"security")&&n>1&&!strcasecmp(a[1],"authorizationdb"))return 1;
 if(!strcasecmp(base,"launchctl")){
  int effect=0,system=0;for(size_t i=1;i<n;i++){
   if(!strcmp(a[i],"load")||!strcmp(a[i],"unload")||!strcmp(a[i],"bootstrap")||!strcmp(a[i],"bootout")||!strcmp(a[i],"enable")||!strcmp(a[i],"disable"))effect=1;
   if(!strncmp(a[i],"system",6)||!strncmp(a[i],"/System/",8)||!strncmp(a[i],"/Library/LaunchDaemons",22))system=1;
  }if(effect&&system)return 1;
 }
 if(!strcasecmp(base,"codesign")){
  int remove=0,system=0;for(size_t i=1;i<n;i++){if(!strcmp(a[i],"--remove-signature"))remove=1;if(mac_destroy_protected(a[i],NULL,remote))system=1;}if(remove&&system)return 1;
 }
 const char *destructive[]={"rm","rmdir","dd","chmod","chown","unlink"};
 for(size_t i=0;i<sizeof destructive/sizeof *destructive;i++)if(!strcasecmp(base,destructive[i])){
  for(size_t j=1;j<n;j++)if(mac_destroy_protected(a[j],workspace,remote))return 1;
 }
 if(!strcmp(base,"command")||!strcmp(base,"exec")||!strcmp(base,"env")){
  if(!strcmp(base,"env"))for(size_t j=1;j<n;j++){
   if((!strcmp(a[j],"-S")||!strcmp(a[j],"--split-string"))&&j+1<n&&mac_destroy_shell(a[j+1],workspace,remote,depth+1))return 1;
   if(!strncmp(a[j],"--split-string=",15)&&mac_destroy_shell(a[j]+15,workspace,remote,depth+1))return 1;
  }
  size_t i=1;while(i<n&&(a[i][0]=='-'||strchr(a[i],'=')))i++;
  if(i<n)return mac_destroy_action(a+i,n-i,workspace,remote,depth+1);
 }
 if((!strcmp(base,"sh")||!strcmp(base,"bash")||!strcmp(base,"zsh"))&&depth<4)
  for(size_t i=1;i+1<n;i++)if(!strcmp(a[i],"-c")||(remote&&a[i][0]=='-'&&a[i][1]!='-'&&strchr(a[i],'c')))return mac_destroy_shell(a[i+1],workspace,remote,depth+1);
 return 0;
}
static inline int mac_remote_refusal(const char *command){
 return mac_destroy_shell(command,NULL,1,0);
}
static int destructive_workspace_request(const char *command,struct json_object *argv,const char *workspace){
 if(!argv)return mac_destroy_shell(command,workspace,0,0);
 size_t n=json_object_array_length(argv);if(!command||n>128)return 1;char *a[130];a[0]=(char *)command;
 for(size_t i=0;i<n;i++){a[i+1]=(char *)json_object_get_string(json_object_array_get_idx(argv,i));if(!a[i+1])return 1;}
 return mac_destroy_action(a,n+1,workspace,0,0);
}
