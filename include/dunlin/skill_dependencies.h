#ifndef DUNLIN_SKILL_DEPENDENCIES_H
#define DUNLIN_SKILL_DEPENDENCIES_H
#ifdef __cplusplus
extern "C" {
#endif
struct json_object;
/* Synchronous, single writer. Borrowed UTF-8 identifiers are valid only in
 * the callback. Return an owned json-c array of {packageId,version} pins,
 * or NULL for unavailable. No downloads, authorization or execution here. */
typedef struct json_object *(*dl_skill_pins)(void *user, const char *source,
                                            const char *package, const char *version);
/* Borrow the host's resolved array of Skill bindings for this call. With
 * frozen != 0 reject stale dependencies without mutation. Otherwise disable
 * blocked catalog entries and attach dependencyIssue in this working copy.
 * On 0 discard the snapshot. Never modify it from the callback. */
int dl_skill_dependencies(struct json_object *rows, int frozen, dl_skill_pins load, void *user);
/* Resolve {source,package,path} in the host's immutable, authorized snapshot.
 * Return the unique enabled, unblocked resource's lowercase SHA-256 borrowed
 * from rows, or NULL on refusal. Serialized with updates. Recheck policy and
 * the hash of the bounded bytes before use. Never open the requested path. */
const char *dl_skill_resource_digest(struct json_object *rows, struct json_object *arguments);
#ifdef __cplusplus
}
#endif
#endif
