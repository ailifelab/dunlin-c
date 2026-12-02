"""Compare model-boundary behavior while retaining both event dialects."""
import json
from pathlib import Path
import sys


def read_trace(path):
    return [json.loads(line) for line in Path(path).read_text().splitlines()]


def compare(upstream, desktop, automatic):
    fields = ("id", "accepted", "first", "second", "nextTurn", "toolBeforeSecond")
    assert all(upstream[key] == desktop[key] for key in fields)
    assert upstream["startsQueuedTurn"] and desktop["startsQueuedTurn"] is automatic
    dsh, dunlin = upstream["timeline"], desktop["timeline"]
    assert dsh.index("step/end") < dsh.index("claim:STEP_INPUT") < dsh.index("user:STEP_INPUT") < dsh.index("model:second")
    claim = dunlin.index("agent.inbox.claimed")
    requests = [index for index, event in enumerate(dunlin) if event == "model:request"]
    assert len(requests) == (4 if automatic else 3)
    first, second, third = requests[:3]
    assert first < claim < second and "chat.commit" in dunlin[claim+1:second]
    if upstream["toolBeforeSecond"]:
        assert max(i for i, event in enumerate(dunlin) if event == "tool.result") < claim
    else:
        assert "chat.commit" in dunlin[first+1:claim]
    if automatic:
        first_end = dunlin.index("turn.end")
        next_start = dunlin.index("turn.start", first_end)
        next_claim = dunlin.index("agent.inbox.claimed", next_start)
        assert second < first_end < next_start < next_claim < third
        assert "chat.commit" in dunlin[next_claim+1:third]
    return dict(id=upstream["id"], accepted=True, sharedFields=fields,
                dshAutomaticNextTurn=True, dunlinAutomaticNextTurn=automatic,
                pinnedTimeline=dsh, dunlinTimeline=dunlin)


reference, actual = map(read_trace, sys.argv[1:3])
expected = ["inbox-after-tool", "inbox-after-text"]
assert [case["id"] for case in reference] == [case["id"] for case in actual] == expected
for reference_case, actual_case in zip(reference, actual):
    print(json.dumps(compare(reference_case, actual_case, "--automatic" in sys.argv[3:]),
                     separators=(",", ":")))
