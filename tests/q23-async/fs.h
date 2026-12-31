// 仅在目标信封翻译单元的计时构建使用，保留每次系统调用。
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
char *qa_mkdtemp(char *);
int qa_mkdir(const char *,mode_t);
int qa_close(int);
int qa_unlink(const char *);
int qa_rmdir(const char *);
int qa_lstat(const char *,struct stat *);
char *qa_realpath(const char *,char *);
ssize_t qa_write(int,const void *,size_t);
int qa_open(const char *,int,mode_t);
#define mkdtemp qa_mkdtemp
#define mkdir qa_mkdir
#define close qa_close
#define unlink qa_unlink
#define rmdir qa_rmdir
#define lstat qa_lstat
#define realpath qa_realpath
#define write qa_write
#define open qa_open
