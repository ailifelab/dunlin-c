#ifndef RESULT_CAPTURE_TEST_FAULTS_H
#define RESULT_CAPTURE_TEST_FAULTS_H
#include <sys/types.h>
ssize_t result_capture_test_pwrite(int,const void *,size_t,off_t);
int result_capture_test_fcntl(int,int,...);
#endif
