#define _DARWIN_C_SOURCE 1
/* Test host only. Substitute names in the unchanged adapter object, never JSON-C. */
#include <json-c/json.h>
#include <stdlib.h>
#include <string.h>
static int fault(const char *name) {
    const char *mode=getenv("DUNLIN_SSH_FAULT");
    return mode && !strcmp(mode,name);
}
void *dc_test_malloc(size_t n) {
    static unsigned calls;
    calls++;
    if((fault("malloc1") && calls==1) || (fault("malloc2") && calls==2))return NULL;
    return malloc(n);
}
char *dc_test_strdup(const char *s) {return fault("strdup")?NULL:strdup(s);}
struct json_object *dc_test_json_object_new_object(void) {
    return fault("jsonobject")?NULL:json_object_new_object();
}
struct json_object *dc_test_json_object_new_string_len(const char *s,int n) {
    return fault("stringlen")?NULL:json_object_new_string_len(s,n);
}
const char *dc_test_json_object_to_json_string_ext(struct json_object *o,int flags) {
    return fault("serialize")?NULL:json_object_to_json_string_ext(o,flags);
}
