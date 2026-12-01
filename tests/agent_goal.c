#include "dunlin/agent_goal.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    dl_goal_state goal={0};
    assert(dl_goal_change(&goal,DL_GOAL_PAUSE,0,&goal)==DL_GOAL_MISSING);
    assert(dl_goal_change(&goal,DL_GOAL_CREATE,0,&goal)==DL_GOAL_OK);
    assert(goal.phase==DL_GOAL_ACTIVE&&goal.armed&&goal.revision==1&&
           goal.max_rounds==DL_GOAL_DEFAULT_ROUNDS&&!goal.started);
    assert(dl_goal_change(&goal,DL_GOAL_CREATE,1,&goal)==DL_GOAL_EXISTS);
    assert(dl_goal_change(&goal,DL_GOAL_RESUME,0,&goal)==DL_GOAL_TRANSITION);
    goal.started=2;
    assert(dl_goal_change(&goal,DL_GOAL_EDIT,1,&goal)==DL_GOAL_BUDGET);
    assert(goal.revision==1&&goal.max_rounds==DL_GOAL_DEFAULT_ROUNDS);
    assert(dl_goal_change(&goal,DL_GOAL_EDIT,2,&goal)==DL_GOAL_OK);
    assert(dl_goal_change(&goal,DL_GOAL_PAUSE,0,&goal)==DL_GOAL_OK);
    assert(goal.phase==DL_GOAL_PAUSED&&!goal.armed&&goal.revision==3);
    assert(dl_goal_change(&goal,DL_GOAL_RESUME,0,&goal)==DL_GOAL_BUDGET);
    assert(dl_goal_change(&goal,DL_GOAL_EDIT,3,&goal)==DL_GOAL_OK);
    assert(dl_goal_change(&goal,DL_GOAL_RESUME,0,&goal)==DL_GOAL_OK);
    assert(dl_goal_change(&goal,DL_GOAL_BLOCK,0,&goal)==DL_GOAL_OK);
    assert(goal.phase==DL_GOAL_BLOCKED&&!goal.armed&&goal.started==2);
    assert(dl_goal_change(&goal,DL_GOAL_FINISH,0,&goal)==DL_GOAL_OK);
    assert(dl_goal_change(&goal,DL_GOAL_RESUME,0,&goal)==DL_GOAL_TRANSITION);
    assert(dl_goal_change(&goal,DL_GOAL_CREATE,DL_GOAL_MAX_COUNT,&goal)==DL_GOAL_OK);
    goal.revision=DL_GOAL_MAX_COUNT;
    assert(dl_goal_change(&goal,DL_GOAL_CLEAR,0,&goal)==DL_GOAL_LIMIT);
    assert(goal.phase==DL_GOAL_ACTIVE&&goal.armed&&goal.revision==DL_GOAL_MAX_COUNT);
    puts("PASS independent C11 goal lifecycle, transition preconditions, exhausted rounds and counter bounds");
}
