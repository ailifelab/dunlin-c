#include "dunlin/agent_goal.h"

dl_goal_status dl_goal_change(const dl_goal_state *current, dl_goal_action action,
    int64_t max_rounds, dl_goal_state *next)
{
    if(!current||!next||current->phase<DL_GOAL_NONE||current->phase>DL_GOAL_COMPLETE||
       action<DL_GOAL_CREATE||action>DL_GOAL_CLEAR||max_rounds<0||
       max_rounds>DL_GOAL_MAX_COUNT||
       (max_rounds&&action!=DL_GOAL_CREATE&&action!=DL_GOAL_EDIT))
        return DL_GOAL_INVALID;
    if(action==DL_GOAL_CREATE){
        if(current->phase!=DL_GOAL_NONE&&current->phase!=DL_GOAL_COMPLETE)
            return DL_GOAL_EXISTS;
        *next=(dl_goal_state){DL_GOAL_ACTIVE,1,max_rounds?max_rounds:DL_GOAL_DEFAULT_ROUNDS,0,1};
        return DL_GOAL_OK;
    }
    if(current->phase==DL_GOAL_NONE)return DL_GOAL_MISSING;
    if(current->revision<1||current->revision>DL_GOAL_MAX_COUNT||current->max_rounds<1||
       current->started<0||current->started>current->max_rounds||
       (current->armed&&current->phase!=DL_GOAL_ACTIVE))return DL_GOAL_INVALID;
    if(current->revision==DL_GOAL_MAX_COUNT)return DL_GOAL_LIMIT;
    dl_goal_state state=*current;
    switch(action){
    case DL_GOAL_EDIT:
        if(max_rounds&&max_rounds<state.started)return DL_GOAL_BUDGET;
        if(max_rounds)state.max_rounds=max_rounds;
        break;
    case DL_GOAL_PAUSE:
    case DL_GOAL_BLOCK:
        if(state.phase!=DL_GOAL_ACTIVE)return DL_GOAL_TRANSITION;
        state.phase=action==DL_GOAL_PAUSE?DL_GOAL_PAUSED:DL_GOAL_BLOCKED;
        state.armed=0;
        break;
    case DL_GOAL_RESUME:
        if(state.phase==DL_GOAL_COMPLETE||state.armed)return DL_GOAL_TRANSITION;
        if(state.started>=state.max_rounds)return DL_GOAL_BUDGET;
        state.phase=DL_GOAL_ACTIVE;
        state.armed=1;
        break;
    case DL_GOAL_FINISH:
        if(state.phase==DL_GOAL_COMPLETE)return DL_GOAL_TRANSITION;
        state.phase=DL_GOAL_COMPLETE;
        state.armed=0;
        break;
    case DL_GOAL_CLEAR:
        state.phase=DL_GOAL_NONE;
        state.armed=0;
        break;
    case DL_GOAL_CREATE:
        return DL_GOAL_INVALID;
    }
    state.revision++;
    *next=state;
    return DL_GOAL_OK;
}
