#ifndef DUNLIN_MACOS_GUEST_ADMIN_H
#define DUNLIN_MACOS_GUEST_ADMIN_H
#include <membership.h>
#include <unistd.h>

/* Touch ID 仅证明本机账户所有者在场。管理员资格必须独立向系统查询。 */
static inline int dc_macos_guest_admin_member(void) {
    uuid_t user, group;
    int member = 0;
    return getuid() == geteuid() &&
           mbr_uid_to_uuid(geteuid(), user) == 0 &&
           mbr_identifier_to_uuid(ID_TYPE_GROUPNAME, "admin", sizeof("admin") - 1, group) == 0 &&
           mbr_check_membership(user, group, &member) == 0 && member == 1;
}
#endif
