#ifndef DUNLIN_MACOS_WORKSPACE_RUNNER_BUNDLE_H
#define DUNLIN_MACOS_WORKSPACE_RUNNER_BUNDLE_H

#include <Security/Security.h>
#include <stdbool.h>
#include <limits.h>

/* 同步读取借用的命令路径，成功时写入调用方缓冲区并返回 1。
 * 仅定位候选外层目录，不授予任何权限。启动前仍需验证运行身份及整个签名包。 */
int dunlin_copilot_command_parent_path(SecStaticCodeRef command, bool nested, char location[PATH_MAX]);

/* Borrow the verified running Command and its static code reference. Return
 * a retained, validated containing Copilot bundle, or NULL. nested selects
 * the packaged Command app layout instead of the flat Command executable. */
SecStaticCodeRef dunlin_copy_copilot_command_bundle(SecCodeRef running,
    SecStaticCodeRef command, bool nested);


#endif
