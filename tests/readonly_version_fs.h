#ifndef DUNLIN_VERSION_PROBE_TEST_FS
#define DUNLIN_VERSION_PROBE_TEST_FS
#include <sys/stat.h>
#include <unistd.h>
int fixture_stat(const char *,struct stat *);
int fixture_lstat(const char *,struct stat *);
int fixture_access(const char *,int);
#define stat(path,st) fixture_stat(path,st)
#define lstat(path,st) fixture_lstat(path,st)
#define access(path,mode) fixture_access(path,mode)
#endif
