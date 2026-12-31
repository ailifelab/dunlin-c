#include <dunlin/approval.h>
#include <dunlin/agent_sdk.h>
#include <dunlin/live_stream.h>
#include <dunlin/trajectory.h>
#include <dunlin/extension_switch.h>
#include <dunlin/skill_dependencies.h>
#include <dunlin/tool_catalog.h>
#include <dunlin/grant_broker.h>
#include <dunlin/agent_presentation.h>
#include <dunlin/mcp_config.h>
#include <dunlin/mcp.h>
#include <dunlin/agent_scheduler.h>
#include <dunlin/compact/input_journal.h>
#include <dunlin/schedule_files.h>
#include <dunlin/dsh_profile.h>
#include <sqlite3.h>
#include <cstdio>

int main()
{
    const dunlin_agent_sdk_v1 required{
        sizeof(dunlin_agent_sdk_v1), DL_SDK_VERSION_V1, AK_ABI, DUNLIN_AGENT_ABI, DL_SDK_REQUIRED_V1
    };
    dunlin_agent_sdk_v1 actual{};
    if (dunlin_agent_sdk_check_v1(&required, &actual) != 0) return 6;
    if (dc_profile_write_todos_v1(nullptr, nullptr, nullptr, nullptr, nullptr) != DC_PROFILE_INVALID)
        return 5;
    dl_live_stream *preview = dl_live_stream_open();
    if (!preview) return 4;
    dl_live_stream_close(preview);
    dl_trajectory_close(nullptr);
    sqlite3 *db = nullptr;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) return 1;
    dl_agent_scheduler *queue = dl_agent_scheduler_open(db, "host", 1);
    if (!queue) {
        sqlite3_close(db);
        return 2;
    }
    dl_agent_job job{};
    bool empty = dl_agent_claim(queue, &job) == DL_SCHED_EMPTY;
    dl_agent_scheduler_close(queue);
    if (sqlite3_close(db) != SQLITE_OK || !empty) return 3;
    std::puts("PASS C++ single executor, empty queue");
}
