#ifndef DUNLIN_FILE_PROTECTION_PROTOCOL_H
#define DUNLIN_FILE_PROTECTION_PROTOCOL_H
#define DUNLIN_REVIEW_PORT L"\\DunlinFileReview"
enum dunlin_file_operation { DL_WRITE=1, DL_REMOVE, DL_RENAME, DL_REPLACE };
typedef struct { ULONG operation; WCHAR path[1024]; } dl_review;
#endif
