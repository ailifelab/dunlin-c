#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "../dunlin-compact/platform/destructive_guard.h"
#include <assert.h>
#include <stdio.h>
int main(void){
 const char *bad[]={"rm -rf /share","rm -rf /share/","rm -rf /","rm -rf /*","rm -rf ~","rm -rf $HOME","rm -rf /Users/somebody","rm -rf /bound/workspace","diskutil eraseDisk APFS X /dev/disk0","diskutil eraseVolume x y z","diskutil partitionDisk x","diskutil zeroDisk x","mkfs.ext4 x","newfs_apfs x","wipefs x","diskpart","clear-disk x","format-volume x","dd if=x of=/dev/disk0","echo x > /dev/rdisk0","csrutil disable","spctl --master-disable","nvram -c","nvram -d x","nvram x=y","kextload x","kextunload x","tccutil reset All","security authorizationdb read x","codesign --remove-signature /usr/bin/true","sudo rm -rf /etc","launchctl bootout system/x","launchctl load /Library/LaunchDaemons/x.plist","systemsetup -setx y","/bin/sh -c 'rm -rf /'","env /bin/rm -rf /etc"};
 const char *good[]={"rm -rf /shared-test","echo rm -rf /share","pwd","ls /","cat /etc/hosts","echo 'rm -rf /'","printf '%s' 'csrutil disable'","git status","diskutil list","csrutil status","nvram -p","launchctl list","rm note.txt","rm -rf /bound/workspace/sub","echo sudo"};
 for(size_t i=0;i<sizeof bad/sizeof *bad;i++){if(!destructive_workspace_request(bad[i],NULL,"/bound/workspace")){fprintf(stderr,"MISSED %s\n",bad[i]);return 1;}printf("BLOCK %s\n",bad[i]);}
 for(size_t i=0;i<sizeof good/sizeof *good;i++){if(destructive_workspace_request(good[i],NULL,"/bound/workspace")){fprintf(stderr,"FALSE BLOCK %s\n",good[i]);return 2;}printf("PASS %s\n",good[i]);}
 puts("PASS macOS hard refusals, workspace roots and actual-command negatives");return 0;
}
