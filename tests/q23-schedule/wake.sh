set -eu
t=$1
p=tests/q23-schedule
python3 -B - "$p" "$t" <<'PY'
from pathlib import Path
import sys
s=Path('dunlin-copilot/macos/Sources/DunlinApp/Workspace/WorkspaceStore.swift').read_text()
template=(Path(sys.argv[1])/'Wake.swift').read_text()
wake=s[s.index('struct ScheduledWake:'):s.index('// C owns the atomic mode')]
poll=s[s.index('  private struct DueChat:'):s.index('  func scheduleGoal(')]
assert 'dc_schedule_next_due' in poll
(Path(sys.argv[2])/'Wake.swift').write_text(template.replace('// WAKE',wake).replace('// POLL',poll))
PY
swiftc -swift-version 5 -parse-as-library -target arm64-apple-macosx26.0 -module-cache-path "$t/cache" -I include -import-objc-header include/dunlin/desktop_schedule.h "$t/Wake.swift" "$3" -o "$t/wake"
shasum -a 256 "$t/Wake.swift" "$t/wake"
env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$t" TMPDIR="$t" CFFIXED_USER_HOME="$t" NO_PROXY=127.0.0.1 python3 -Bu "$p/wake.py" "$2" "$3" "$t/wake"
