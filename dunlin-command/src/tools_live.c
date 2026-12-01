/* CLI-only instance of the existing supervisor. Include system declarations
 * before renaming read, so libc aliases/fortification never alter the shim. */
#define _GNU_SOURCE
#include <unistd.h>
#include "live.h"
#define read cli_live_read
#define ah_linux_tools cli_live_tools
#define ah_linux_tool_enable cli_live_tool_enable
#define ah_linux_tools_close cli_live_tools_close
#define ah_linux_tools_root_identity cli_live_tools_root_identity
#define ah_linux_tools_search_path cli_live_tools_search_path
#define ah_linux_process_run cli_live_process_run
#define ah_posix_approved_process cli_live_approved_process
/* The persistent host transport has one public instance in Compact. */
#define DUNLIN_COMPACT_NO_PERSISTENT_TRANSPORT
#include "../../dunlin-compact/platform/tools.c"
