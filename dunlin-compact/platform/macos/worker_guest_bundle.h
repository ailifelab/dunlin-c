#ifndef DUNLIN_MACOS_WORKER_GUEST_BUNDLE_H
#define DUNLIN_MACOS_WORKER_GUEST_BUNDLE_H

#include <limits.h>

#define DUNLIN_WORKER_HELPER_NAME "dunlin-worker-guest-helper"
#define DUNLIN_WORKER_KERNEL_NAME "worker-guest-kernel"
#define DUNLIN_WORKER_RAMDISK_NAME "worker-guest-base.gz"
#define DUNLIN_WORKER_MANIFEST_NAME "worker-guest.sha256"

enum { DUNLIN_WORKER_CDHASH_BYTES = 20 };

typedef struct {
    char helper[PATH_MAX];
    char kernel[PATH_MAX];
    char ramdisk[PATH_MAX];
    char bundled_helper[PATH_MAX];
    unsigned char helper_cdhash[DUNLIN_WORKER_CDHASH_BYTES];
    char assets_sha256[65];
} dunlin_worker_guest_files;

/* Copy signed assets of the current application into an exclusively owned
 * private directory. task is borrowed and must stay pinned until worker stop.
 * The ramdisk is a private copy open to later package staging. Returns 0 with
 * absolute paths and the staged helper's authenticated CodeDirectory digest,
 * and a hex digest of the three signed asset digests, or -1 with errno and
 * no published paths. The bundled path requires live
 * authentication against that digest before execution. Removes copies from
 * a failed attempt, preserving any prior files. */
int dunlin_worker_guest_stage_from_self(int task, dunlin_worker_guest_files *files);

/* 与上述接口同一借用期、线程及错误约定，仅供独立脚本任务。
 * 引导文件可为已校验的原始 cpio，不可用于追加插件包。 */
int dunlin_worker_guest_stage_script_from_self(int task, dunlin_worker_guest_files *files);

#endif
