"""Keep selected historical trajectory pages during actual native live refresh."""

import ctypes
import http.server
import json
import os
from pathlib import Path
import re
import signal
import sqlite3
import subprocess
import sys
import threading
import time

from macos_trajectory_usage import ANSWER, Model, PROMPT, seed, wait


CHAT = "owned-trajectory"
ROWS = 52
EVENTS = 54
MARKER = "Earlier-page-owned-event"


def reader(data, filename):
    return sqlite3.connect((data / filename).as_uri() + "?mode=ro", uri=True)


def trajectory_epoch(data):
    with reader(data, "conversations.sqlite") as database:
        epoch, = database.execute("SELECT epoch FROM trace_chat_epochs WHERE chat=?", (CHAT,)).fetchone()
    return epoch


def set_scroll_position(pid, index, position):
    accessibility = ctypes.CDLL("/System/Library/Frameworks/ApplicationServices.framework/ApplicationServices")
    foundation = ctypes.CDLL("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation")
    pointer = ctypes.c_void_p
    integer = ctypes.c_long
    for library, name, args, result in (
        (accessibility, "AXUIElementCreateApplication", [ctypes.c_int], pointer),
        (accessibility, "AXUIElementCopyAttributeValue", [pointer, pointer, ctypes.POINTER(pointer)], ctypes.c_int),
        (accessibility, "AXUIElementSetAttributeValue", [pointer, pointer, pointer], ctypes.c_int),
        (foundation, "CFStringCreateWithCString", [pointer, ctypes.c_char_p, ctypes.c_uint32], pointer),
        (foundation, "CFNumberCreate", [pointer, integer, pointer], pointer),
        (foundation, "CFArrayGetCount", [pointer], integer),
        (foundation, "CFArrayGetValueAtIndex", [pointer, integer], pointer),
        (foundation, "CFEqual", [pointer, pointer], ctypes.c_bool),
        (foundation, "CFRelease", [pointer], None),
    ):
        api = getattr(library, name)
        api.argtypes, api.restype = args, result

    def string(name):
        return foundation.CFStringCreateWithCString(None, name.encode(), 0x08000100)

    children, role, value, scrollbar = map(string, ("AXChildren", "AXRole", "AXValue", "AXScrollBar"))
    app = accessibility.AXUIElementCreateApplication(pid)
    number = foundation.CFNumberCreate(None, 13, ctypes.byref(ctypes.c_double(position)))
    current = -1

    def visit(element, depth):
        nonlocal current
        if depth >= 18 or current >= index:
            return False
        current += 1
        if current == index:
            native_role = pointer()
            assert accessibility.AXUIElementCopyAttributeValue(element, role, ctypes.byref(native_role)) == 0
            try:
                assert foundation.CFEqual(native_role, scrollbar), "AX tree shifted before scrollbar action"
            finally:
                foundation.CFRelease(native_role)
            status = accessibility.AXUIElementSetAttributeValue(element, value, number)
            assert status == 0, f"scrollbar AXValue failed: {status}"
            return True
        descendants = pointer()
        if accessibility.AXUIElementCopyAttributeValue(element, children, ctypes.byref(descendants)) == 0:
            try:
                for offset in range(foundation.CFArrayGetCount(descendants)):
                    if visit(foundation.CFArrayGetValueAtIndex(descendants, offset), depth + 1):
                        return True
            finally:
                foundation.CFRelease(descendants)
        return False

    try:
        assert visit(app, 0), "scrollbar vanished before AXValue action"
    finally:
        for item in (app, number, children, role, value, scrollbar):
            foundation.CFRelease(item)


def seed_history(sdk, data):
    library = ctypes.CDLL(str(sdk))
    pointer, string = ctypes.c_void_p, ctypes.c_char_p
    for name, arguments, result in (
        ("dl_trajectory_open", [string], pointer),
        ("dl_trajectory_close", [pointer], None),
        ("dl_trajectory_begin", [pointer, string, string, string, string, ctypes.c_longlong, string], pointer),
        ("dl_trajectory_event", [pointer, string, string, ctypes.c_size_t], None),
        ("dl_trajectory_finish", [pointer, string, ctypes.c_longlong], None),
    ):
        function = getattr(library, name)
        function.argtypes, function.restype = arguments, result

    def emit(span, kind, **fields):
        payload = json.dumps(fields).encode()
        library.dl_trajectory_event(span, kind.encode(), payload, len(payload))

    epoch = trajectory_epoch(data)
    writer = library.dl_trajectory_open(os.fsencode(data))
    assert writer
    try:
        for index in range(ROWS):
            event_fixture = index == ROWS - 2
            name = f"Fixture history {index:02d}"
            # Keep one row in the current first page, with enough events to paginate.
            span = library.dl_trajectory_begin(
                writer, epoch.encode(), f"fixture-{index}".encode(), name.encode(), b"chat", 0, None
            )
            assert span, index
            emit(span, "model.request")
            if event_fixture:
                emit(span, MARKER)
                for sequence in range(EVENTS):
                    emit(span, "fixture.event", sequence=sequence)
            total = 700 + index
            emit(span, "model.metrics", input_tokens=total - 10, output_tokens=10, total_tokens=total)
            library.dl_trajectory_finish(span, b"completed", 0)
    finally:
        library.dl_trajectory_close(writer)

    with reader(data, "trajectory.sqlite") as database:
        segments = database.execute("SELECT id, model FROM segments WHERE chat=? ORDER BY rowid", (epoch,)).fetchall()
        assert len(segments) == ROWS
        event = database.execute("SELECT id FROM events WHERE kind=?", (MARKER,)).fetchone()
        assert event
        return segments, event[0]


def exercise(stage, app, opener, driver, data, segments, older_event, server):
    executable = app / "Contents/MacOS/Dunlin Copilot"
    pid = int(subprocess.check_output(
        [opener, app, data, stage / "home", stage / "tmp"], text=True, timeout=20
    ))

    def owned():
        cmd = subprocess.run(["ps", "-p", str(pid), "-o", "comm="], capture_output=True, text=True)
        return cmd.stdout.strip() == str(executable)

    def ax(*arguments):
        assert owned()
        return subprocess.check_output([driver, str(pid), *arguments], text=True, timeout=10).strip()

    def dump():
        return ax("dump").split(" AXMenuBar ", 1)[0]

    def capture(name, text):
        (stage / f"{name}.ax").write_text(text + "\n")

    def find(pattern):
        return wait(lambda: re.search(pattern, dump(), re.M), pattern)

    def press(target):
        assert ax("press", target) == "0", target

    def scroll_pane(pattern, position):
        scrollbar = int(find(pattern).group(1))
        assert owned()
        set_scroll_position(pid, scrollbar, position)

    def select(segment, model):
        target = f"trajectory.segment-usage.{segment}"
        row = find(r"\b(" + re.escape(target) + "|" + re.escape(model) + r")\b").group(1)
        assert ax("select", row) == "0", row

    def trace_usage(total):
        return rf"trajectory\.usage[^\n]*{total} Token"

    def segment_rows(state):
        table = state.split(" AXOutline trajectory.segments ", 1)[-1].split(" AXColumn ", 1)[0]
        return re.findall(r"^(\d+) AXRow\s*$", table, re.M)

    def older_rows():
        state = dump()
        rows = segment_rows(state)
        if len(rows) == ROWS + 1:
            capture("segments-paged", state)
            return rows

    try:
        wait(owned, "isolated native app")
        find("chat.row." + CHAT)
        press("chat.row." + CHAT)
        find("chat.send")
        assert ax("set", "输入消息", PROMPT) == "0"
        press("chat.send")
        find(re.escape(ANSWER))
        press("trajectory.open")
        find("实时观察")
        assert server.accepted == 1

        segment, model = segments[-2]
        select(segment, model)
        find(trace_usage(700 + ROWS - 2))
        scroll_pane(r"trajectory\.search[\s\S]*?\n(\d+) AXScrollBar", 0)
        find("加载更早的事件")
        press("加载更早的事件")
        marker = rf"trajectory\.event\.{older_event}(?!\d)"

        def visible_older_event():
            state = dump()
            return state if re.search(marker, state) else None

        capture("events-loaded", wait(visible_older_event, f"older event {older_event} after explicit paging"))
        time.sleep(1.75)
        events_after = dump()
        capture("events-after-poll", events_after)
        event_kept = bool(re.search(marker, events_after))
        print(f"older event {older_event} visible after live poll: {event_kept}", flush=True)

        find("更早的回合")
        press("更早的回合")
        old_segment, old_model = segments[0]
        # SwiftUI leaves offscreen rows in the AX table but omits their text.
        # The API's descending cursor order puts this oldest fixture last.
        rows = wait(older_rows, "all fixture rows and the active row after paging")
        assert ax("select", f"#{rows[-1]}") == "0", "select the oldest row"
        selection = dump()
        if not re.search(trace_usage(700), selection):
            scroll_pane(r"trajectory\.segments[\s\S]*?\n(\d+) AXScrollBar", 1)
            select(old_segment, old_model)
            find(trace_usage(700))
        capture("segment-loaded", dump())
        time.sleep(1.75)
        segment_after = dump()
        capture("segment-after-poll", segment_after)
        paged_count = len(segment_rows(segment_after))
        segment_kept = bool(re.search(trace_usage(700), segment_after))
        print(f"live poll retained {paged_count} rows and selected old segment {old_segment}: {segment_kept}", flush=True)

        assert "实时观察" in segment_after, "stream settled before checking live poll"
        server.release_usage.set()
        wait(lambda: "实时观察" not in dump(), "native turn has settled")
        after_settle = dump()
        capture("after-settle", after_settle)
        segment_on_settle = bool(re.search(trace_usage(700), after_settle))
        print(f"older segment selected after live turn settles: {segment_on_settle}", flush=True)
        assert server.accepted == 1
        with reader(data, "trajectory.sqlite") as database:
            terminals = database.execute(
                "SELECT status FROM segments WHERE chat=? ORDER BY rowid",
                (trajectory_epoch(data),),
            ).fetchall()
        assert terminals == [("completed",)] * (ROWS + 1)
        assert paged_count == ROWS + 1 and event_kept and segment_kept and segment_on_settle, (
            "live refresh discarded paginated history"
        )
    except BaseException:
        if owned():
            capture("failure", dump())
        raise
    finally:
        server.release_usage.set()
        if owned():
            os.kill(pid, signal.SIGTERM)
            wait(lambda: not owned(), "owned application exited")


def main():
    stage, app, opener, driver, sdk = [Path(argument).resolve() for argument in sys.argv[1:]]
    stage.mkdir(mode=0o700)
    data = stage / "data"
    for path in (stage / "home", stage / "tmp", data):
        path.mkdir(mode=0o700)
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
        server.accepted = 0
        server.release_usage = threading.Event()
        seed(sdk, data, f"http://127.0.0.1:{server.server_port}/v1")
        segments, older_event = seed_history(sdk, data)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            exercise(stage, app, opener, driver, data, segments, older_event, server)
        finally:
            server.release_usage.set()
            server.shutdown()


if __name__ == "__main__":
    main()
