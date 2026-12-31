#ifndef DUNLIN_GUEST_INTERNAL_H
#define DUNLIN_GUEST_INTERNAL_H
#include "dunlin/identity.h"
#include <limits.h>
/* 只供串行宿主在一次调用内使用，禁止把路径或目录写者交给插件。 */
long long dc_guest_resolve(const dc_guest_session *, char id[65], char directory[PATH_MAX]);
#endif
