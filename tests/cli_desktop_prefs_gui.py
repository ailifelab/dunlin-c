"""直接运行原生偏好编解码与 Command 交叉验证。参数为 CLI SDK。"""
import ctypes as C
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cli_desktop_prefs import filename, mac, read, review, run, seed, show, write


def swift(base, file):
    # 直接编译产品原文件和真实 Codable 的存储字段，剔除仅依赖模型预算、视图及设备的函数。
    source = Path(__file__).resolve().parents[1]/"dunlin-copilot/macos/Sources/DunlinApp"
    models = (source/"Providers/Models.swift").read_text(encoding="utf-8")
    media = (source/"Platform/Media/MediaViews.swift").read_text(encoding="utf-8")
    main = base/"main.swift"
    main.write_text(
        "import Foundation\n" +
        models[models.index("struct ContextPreferences:"):models.index("  func request(for p:ModelProfile")] + "}\n" +
        models[models.index("struct KnowledgePreferences:"):models.index("struct Chat: Codable")] +
        media[media.index("struct MediaPreferences:"):media.index("struct MediaCallRecord:")] + r"""
let file = URL(fileURLWithPath:CommandLine.arguments[2])
if CommandLine.arguments[1] == "create" {
    var general = GeneralPreferences()
    general.textSize = .small
    general.sendKey = .commandReturn
    general.turnTimeout = .standard
    general.defaultPermissionMode = "agent"
    var prefs = DesktopSettings(profileID: "m2", theme: "light", showReasoning: true, context: ContextPreferences(),
        defaultProfileID: "m0", knowledge: KnowledgePreferences(), general: general, media: MediaPreferences(),
        settingsSection: "通用")
    prefs.media?.providerID = "PRIVATE_PROVIDER"
    try JSONEncoder().encode(prefs).write(to:file, options:.atomic)
} else {
    var prefs = try JSONDecoder().decode(DesktopSettings.self, from:Data(contentsOf:file))
    precondition(prefs.defaultProfileID == "m0" && prefs.profileID == "m2")
    precondition(prefs.media?.providerID == "PRIVATE_PROVIDER" && prefs.settingsSection == "通用")
    precondition(prefs.general?.textSize == .large && prefs.general?.sendKey == .returnKey)
    precondition(prefs.theme == "dark" && !prefs.showReasoning)
    precondition(prefs.general?.defaultPermissionMode == "request")
    precondition(prefs.general?.turnTimeoutSeconds == 600 && prefs.general?.projectInboxAutoTurn == true)
    precondition(prefs.knowledge?.memory == true && prefs.knowledge?.rag == true)
    precondition(prefs.context?.summaryOutput == 384 && prefs.context?.threshold == 0.63)
    precondition(prefs.context?.retainTurns == 4 && prefs.context?.omitHistoryImages == true)
    prefs.general?.turnTimeout = .standard
    precondition(prefs.general?.turnTimeoutSeconds == nil)
    prefs.general?.sendKey = .commandReturn
    prefs.general?.defaultPermissionMode = "agent"
    prefs.context?.automatic = false
    prefs.knowledge?.rag = false
    try JSONEncoder().encode(prefs).write(to:file, options:.atomic)
}
""", encoding="utf-8")
    binary = base/"native"
    subprocess.run(["swiftc", "-module-cache-path", str(base/"modules"), str(source/"Settings/GeneralPreferences.swift"),
                    str(main), "-o", str(binary)], check=True, timeout=120, cwd=str(base))

    def invoke(mode):
        subprocess.run([str(binary), mode, str(file)], check=True, timeout=20, cwd=str(base))
    return invoke


def glib(base, file):
    # 使用与 GTK 相同的 GKeyFile API 重新打开文件，核验字符串转义和跨节内容。
    lib = C.CDLL("libglib-2.0.so.0" if not mac else "/opt/homebrew/lib/libglib-2.0.dylib")
    P, S, I = C.c_void_p, C.c_char_p, C.c_int
    for name, params, result in (
            ("g_key_file_new", [], P), ("g_key_file_unref", [P], None),
            ("g_key_file_load_from_file", [P, S, I, P], I), ("g_key_file_save_to_file", [P, S, P], I),
            ("g_key_file_set_string", [P, S, S, S], None), ("g_key_file_get_string", [P, S, S, P], P),
            ("g_free", [P], None)):
        fn = getattr(lib, name)
        fn.argtypes, fn.restype = params, result

    def invoke(mode):
        obj = lib.g_key_file_new()
        assert obj

        def set_value(key, value, group="interface"):
            lib.g_key_file_set_string(obj, group.encode(), key.encode(), value.encode())

        def get(key, group="interface"):
            value = lib.g_key_file_get_string(obj, group.encode(), key.encode(), None)
            assert value
            try:
                return C.string_at(value).decode()
            finally:
                lib.g_free(value)

        try:
            private = " PRIVATE_外观\nx\\b"
            if mode == "create":
                set_value("data", private, "other")
                set_value("theme", "light")
                set_value("text-size", "small")
                set_value("send-key", "control-return")
                set_value("default-model", "m0")
                set_value("show-reasoning", "true")
                set_value("sourceKey", private)
                set_value("token", private, "auth")
            else:
                assert lib.g_key_file_load_from_file(obj, os.fsencode(file), 0, None)
                assert get("sourceKey") == get("token", "auth") == get("data", "other") == private
                assert get("theme") == "dark" and get("default-model") == "m0"
                assert get("text-size") == "large" and get("send-key") == "return"
                assert get("memory") == get("rag") == get("project-inbox-auto-turn") == "true"
                assert get("show-reasoning") == "false"
                set_value("send-key", "control-return")
                set_value("rag", "false")
                set_value("automatic-compression", "false")
            assert lib.g_key_file_save_to_file(obj, os.fsencode(file), None)
        finally:
            lib.g_key_file_unref(obj)
    return invoke


def native(base):
    root = seed(base)
    file = root/filename
    gui = (swift if mac else glib)(base, file)
    gui("create")
    before = show(root)
    assert before["defaultModel"]["defaultProfileID"] == "m0"
    assert before["settings"]["show-reasoning"] and before["settings"]["text-size"] == "small"
    assert before["settings"]["send-key"] == ("command-return" if mac else "control-return")
    if mac:
        assert before["settings"]["turn-timeout"] == 0
        assert before["settings"]["default-permission"] == "agent"
        assert read(root, "permissions.get", chat="second")["mode"] == "agent"
        before = review(root, before, "default-permission", "request")
    stage = write(root, before, "theme", "dark", "text-size", "large", "send-key", "return", "show-reasoning", "false")
    args = ["turn-timeout", "600", "threshold-percent", "63", "retain-turns", "4",
            "summary-output", "384", "omit-history-images", "true"] if mac else []
    saved = review(root, stage, "memory", "true", "rag", "true", "project-inbox-auto-turn", "true", *args)
    assert saved["settings"]["automatic-compression"] and saved["settings"]["rag"]
    assert read(root, "permissions.get", chat="second")["mode"] == "request"
    gui("reopen")
    latest = show(root)
    assert latest["etag"] != saved["etag"] and latest["defaultModel"] == before["defaultModel"]
    assert not latest["settings"]["automatic-compression"] and not latest["settings"]["rag"]
    assert latest["settings"]["send-key"] == ("command-return" if mac else "control-return")
    if mac:
        assert latest["settings"]["turn-timeout"] == 0
        assert read(root, "permissions.get", chat="second")["mode"] == "agent"
    print("PASS", "Swift DesktopSettings + GeneralPreferences" if mac else "GTK GKeyFile",
          "native encode -> CLI read/write -> native decode and edit -> CLI and SDK readback")


if __name__ == "__main__":
    run(native)
