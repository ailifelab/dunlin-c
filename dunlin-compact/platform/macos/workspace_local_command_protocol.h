#ifndef DUNLIN_MACOS_PROJECT_COMMAND_PROTOCOL_H
#define DUNLIN_MACOS_PROJECT_COMMAND_PROTOCOL_H

/* Private launch protocol. The parent opens and authenticates the helper,
 * lends the pinned workspace and a single-use bookmark, then owns the
 * lifetime write end. Closing it requests cancellation. Only the helper
 * writes fixed-size start/settlement frames; child output uses stdout/stderr. */
enum {
    dc_command_bookmark_fd = 3,
    dc_command_workspace_fd = 4,
    dc_command_lifetime_fd = 5,
    dc_command_settlement_fd = 6,
    dc_command_shell_fd = 7,
    dc_command_bookmark_limit = 65536,
    dc_command_arg_limit = 65,
    dc_command_frame_size = 5,
    dc_command_started = 1,
    dc_command_exited = 2,
    dc_command_interrupted = 3,
    dc_command_refused = 4
};
#define DC_COMMAND_PERSISTENT_SHELL "--dunlin-persistent-shell"
/* 命令预检与签名执行器共用固定的搜索范围，不继承调用者的 PATH。 */
#define DC_COMMAND_SEARCH_PATH "/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin"

#endif
