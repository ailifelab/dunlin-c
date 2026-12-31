/* 整包由宿主从绑定工作区的显式清单生成，原始字节不进入模型参数、命令行或聊天。 */
#include <zlib.h>
#include <errno.h>

static int upload_source_valid(const char *path){
    return path&&dc_project_script_input_allowed(path)&&!strpbrk(path,"\r\n")&&*path!='-';
}

static int upload_valid(J *upload){
    if(!json_object_is_type(upload,json_type_object)||json_object_object_length(upload)!=2||
       !ssh_write_path(str(upload,"path")))return 0;
    if(get(upload,"source"))return upload_source_valid(str(upload,"source"));
    J *files=get(upload,"files");
    if(!json_object_is_type(files,json_type_array))return 0;
    size_t count=json_object_array_length(files);
    if(!count||count>256)return 0;
    for(size_t i=0;i<count;i++){
        J *item=json_object_array_get_idx(files,i);
        if(!json_object_is_type(item,json_type_string))return 0;
        const char *path=json_object_get_string(item);
        size_t n=strlen(path);
        if(n>100||n!=(size_t)json_object_get_string_len(item)||!upload_source_valid(path))return 0;
        for(size_t j=0;j<i;j++)if(!strcmp(path,ssh_word(files,j)))return 0;
    }
    return 1;
}

/* 固定普通文件头，忽略本机用户、扩展属性、时间戳和特权位。 */
static void upload_header(unsigned char *block,const char *path,size_t length){
    char *header=(char *)block;
    memcpy(header,path,strlen(path));
    snprintf(header+100,8,"%07o",0644);
    snprintf(header+108,8,"%07o",0);
    snprintf(header+116,8,"%07o",0);
    snprintf(header+124,12,"%011zo",length);
    snprintf(header+136,12,"%011o",0);
    memset(header+148,' ',8);
    header[156]='0';
    memcpy(header+257,"ustar\00000",8);
    unsigned sum=0;
    for(size_t i=0;i<512;i++)sum+=block[i];
    snprintf(header+148,7,"%06o",sum);
}

static int upload_read(int root,const char *path,int archive,unsigned char **bytes,size_t *used){
    int fd=dc_project_open_relative(root,path,0);
    if(fd<0)return 0;
    struct stat before,after;
    int ok=0;
    if(fstat(fd,&before)||before.st_size<0||before.st_size>ssh_file_limit)goto done;
    size_t length=(size_t)before.st_size;
    size_t padded=archive?512+((length+511)/512)*512:length;
    size_t end=*used+padded;
    size_t total=end+(archive?1024:0);
    if(total>ssh_file_limit)goto done;
    unsigned char *next=realloc(*bytes,total?total:1);
    if(!next)goto done;
    *bytes=next;
    if(archive){
        memset(next+*used,0,total-*used);
        upload_header(next+*used,path,length);
    }
    unsigned char *dest=next+*used+(archive?512:0);
    size_t offset=0;
    while(offset<length){
        ssize_t n=read(fd,dest+offset,length-offset);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)goto done;
        offset+=(size_t)n;
    }
    if(fstat(fd,&after)||after.st_nlink!=1||before.st_size!=after.st_size||
       before.st_ctimespec.tv_sec!=after.st_ctimespec.tv_sec||
       before.st_ctimespec.tv_nsec!=after.st_ctimespec.tv_nsec)goto done;
    *used=end;
    ok=1;
done:
    close(fd);
    return ok;
}

static int upload_snapshot(ssh_job *job,J *upload){
    int root=open(job->root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    if(root<0)return 0;
    struct stat st;
    int ok=!fstat(root,&st)&&(uint64_t)st.st_dev==job->device&&(uint64_t)st.st_ino==job->inode;
    J *files=get(upload,"files");
    size_t count=files?json_object_array_length(files):1;
    for(size_t i=0;ok&&i<count;i++){
        const char *path=files?ssh_word(files,i):str(upload,"source");
        ok=upload_read(root,path,files!=NULL,&job->payload,&job->length);
    }
    close(root);
    if(!ok||!files)return ok;
    z_stream stream={0};
    if(deflateInit2(&stream,Z_DEFAULT_COMPRESSION,Z_DEFLATED,15+16,8,Z_DEFAULT_STRATEGY)!=Z_OK)return 0;
    stream.next_in=job->payload;
    stream.avail_in=(uInt)(job->length+1024);
    stream.avail_out=(uInt)deflateBound(&stream,stream.avail_in);
    unsigned char *gzip=malloc(stream.avail_out);
    stream.next_out=gzip;
    ok=gzip&&deflate(&stream,Z_FINISH)==Z_STREAM_END&&stream.total_out<=ssh_file_limit;
    deflateEnd(&stream);
    if(!ok){free(gzip);return 0;}
    free(job->payload);
    job->payload=gzip;
    job->length=stream.total_out;
    return 1;
}

static int upload_command(dc_ssh_tool_run *run,J *host,J *upload,ssh_job *job,
                          char command[16385],char metadata[192]){
    const char *path=str(upload,"path");
    char hash[65],key[80];
    dc_sha256(path,strlen(path),hash);
    snprintf(key,sizeof key," write:%s ",hash);
    ssh_write_cursor previous={0};
    if(!ssh_previous_part(run,host,key,&previous)||previous.digest[0])return 0;
    dc_sha256(job->payload,job->length,hash);
    snprintf(metadata,192,"%supload %zu %s",key,job->length,hash);
    int n=snprintf(command,16385,"%s%s 0 0 - - 0 7 %s",ssh_writer,path,hash);
    return n>0&&n<16385;
}
