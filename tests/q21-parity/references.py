"""直接调用同一 C 库的项目引用选择器，对比未传、显式空、旧摘要和新摘要。"""
import ctypes as C
import json
from fixture import FILE, check, digest


def compare(seed, invoke):
    lib = seed.lib
    p, s, i = C.c_void_p, C.c_char_p, C.c_int
    for fn, args, result in (
        ("json_tokener_parse", [s], p), ("json_object_put", [p], i),
        ("json_object_to_json_string", [p], s),
        ("dc_project_references", [p, p, i, C.POINTER(s)], p),
        ("dc_project_reference_input", [s, p], p),
    ):
        entry = getattr(lib, fn)
        entry.argtypes, entry.restype = args, result

    old = digest(FILE.encode())
    content = "Q21_CHANGED_" + "y" * 7000
    new = digest(content.encode())
    result = {}

    def project_docs(selection):
        error = s()
        project = lib.json_tokener_parse(json.dumps(dict(path=str(seed.project), context=["sample.txt"])).encode())
        choices = None if selection is None else lib.json_tokener_parse(json.dumps(selection).encode())
        docs = expanded = None
        try:
            check(project and (selection is None or choices), "引用参数异常")
            docs = lib.dc_project_references(project, choices, int(selection is None), C.byref(error))
            if not docs:
                return {"error": error.value.decode() if error.value else ""}
            rows = json.loads(lib.json_object_to_json_string(docs))
            expanded = lib.dc_project_reference_input(b"Q21_LOCAL", docs)
            check(expanded, "缺少展开文本")
            wire = C.string_at(expanded)
            return {"sha256": [r["sha256"] for r in rows], "changed_in_input": content.encode() in wire,
                    "input_bytes": len(wire)}
        finally:
            if expanded:
                lib.dc_free(expanded)
            for ptr in (docs, choices, project):
                if ptr:
                    lib.json_object_put(ptr)

    # 主动改变的只有本轮私有项目文件。无模型、网络或任务，展开结果只留摘要和字节数。
    pre = invoke("project-references proj")["references"]
    check(pre == [dict(path="sample.txt", baselineSHA=old, currentSHA=old, state="current")], pre)
    seed.doc.write_bytes(content.encode())
    try:
        post = invoke("project-references proj")["references"]
        check(post == [dict(path="sample.txt", baselineSHA=old, currentSHA=new, state="changed")], post)
        result.update(before=pre, after=post, omitted=project_docs(None), empty=project_docs([]),
                      stale=project_docs([dict(path="sample.txt", sha256=old)]),
                      current=project_docs([dict(path="sample.txt", sha256=new)]))
        check(result["stale"].get("error") and result["empty"]["sha256"] == [] and
              not result["empty"]["changed_in_input"] and result["current"]["sha256"] == [new] and
              result["current"]["changed_in_input"], "摘要、空选择或正文校验异常")
        result["omitted_includes_changed"] = result["omitted"].get("changed_in_input", False)
        return result
    finally:
        seed.doc.write_bytes(FILE.encode())
