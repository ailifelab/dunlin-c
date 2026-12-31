/* 只为审核和持久化还原系统只读映射的原路径。运行时始终使用实际挂载的资源。
 * 目录名不能证明来源，必须同时验证内核挂载信息、文件身份和当前进程签名。 */
#include <sys/mount.h>
#include <uuid/uuid.h>

static int compat_mapped_pair(const char *mapped,const char *original,const char *suffix,int directory){
 char left[PATH_MAX],right[PATH_MAX],resolved[PATH_MAX];
 int a=snprintf(left,sizeof left,"%s%s",mapped,suffix);
 int b=snprintf(right,sizeof right,"%s%s",original,suffix);
 if(a<0||b<0||a>=(int)sizeof left||b>=(int)sizeof right||
    !realpath(left,resolved)||strcmp(resolved,left)||!realpath(right,resolved)||strcmp(resolved,right))return 0;
 struct stat x,y;
 if(lstat(left,&x)||lstat(right,&y)||x.st_dev==y.st_dev||x.st_ino!=y.st_ino||
    x.st_uid!=y.st_uid||x.st_gid!=y.st_gid||x.st_mode!=y.st_mode||x.st_size!=y.st_size)return 0;
 return directory?S_ISDIR(x.st_mode):S_ISREG(x.st_mode);
}

static int compat_mapped_source(const char *assets,char source[PATH_MAX]){
 struct statfs fs;
 const unsigned flags=MNT_LOCAL|MNT_RDONLY|MNT_NODEV|MNT_NOSUID|MNT_DONTBROWSE;
 if(!strstr(assets,"/AppTranslocation/")||statfs(assets,&fs)||
    strcmp(fs.f_fstypename,"nullfs")||(fs.f_flags&flags)!=flags)return 0;
 const char *mount=fs.f_mntonname,*original=fs.f_mntfromname;
 const char *id=strstr(mount,"/AppTranslocation/"),*name=strrchr(original,'/');
 uuid_t uuid;
 if(!id||uuid_parse(id+strlen("/AppTranslocation/"),uuid)||*original!='/'||
    !name||strlen(name)<=5||strcmp(name+strlen(name)-4,".app"))return 0;
 char bundle[PATH_MAX],expected[PATH_MAX];
 const char *suffix="/Contents/Resources/ExtensionAssets";
 int a=snprintf(bundle,sizeof bundle,"%s/d%s",mount,name);
 int b=snprintf(expected,sizeof expected,"%s%s",bundle,suffix);
 int c=snprintf(source,PATH_MAX,"%s%s",original,suffix);
 if(a<0||a>=(int)sizeof bundle||b<0||b>=(int)sizeof expected||c<0||c>=PATH_MAX||
    strcmp(expected,assets))return 0;
 return compat_mapped_pair(bundle,original,"",1)&&
        compat_mapped_pair(bundle,original,"/Contents/MacOS/Dunlin Copilot",0)&&
        compat_mapped_pair(bundle,original,suffix,1)&&
        compat_mapped_pair(bundle,original,"/Contents/Resources/ExtensionAssets/assets.json",0);
}
