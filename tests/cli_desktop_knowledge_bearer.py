"""参数为 compile.py 生成的目录及测试 SDK。仅替换 macOS 嵌入凭据读取函数。"""
from pathlib import Path
import hashlib
import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cli_desktop_knowledge as kb


def link(base):
    # 测试目录单独重链，保留生产入口和原生对象，不向运行时开放测试开关。
    out = Path(kb.cli)
    commands = [json.loads(line) for line in (out / "commands.jsonl").read_text().splitlines()]
    native, link_args = commands[-2:]
    assert native[0] == link_args[0] == "cc" and native[-3].endswith("/desktop_owner_macos.m")
    assert native[-1] == str(out / "desktop_owner_macos.o") and link_args.count(native[-1]) == 1
    stub = Path(__file__).with_suffix(".c").resolve()
    replacement = str(base / "owner.o")
    subprocess.run(native[:-1] + [replacement, "-Dcli_desktop_owner_macos_embedding_load=unused_embedding_load"], check=True)
    subprocess.run(["cc", "-mmacosx-version-min=26.0", "-c", stub, "-o", base / "stub.o"], check=True)
    link_args[link_args.index(native[-1])] = replacement
    kb.cli = str(base / "fixture-cli")
    subprocess.run(link_args[:-2] + [base / "stub.o", "-o", kb.cli], check=True)


def exercise(base, server):
    root = kb.seed(base)
    port = str(server.server_port)
    binding = "local/" + hashlib.sha256(f"{port} 0 2 fixture r1".encode()).hexdigest()
    os.environ.update(KB_TEST_ROOT=str(root), KB_TEST_BINDING=binding, KB_TEST_MODE="missing")
    record = base / "vault-count"
    enable = ("knowledge-index-enable", "fixture", "r1", port, "2", "ipv4")
    tick = ("knowledge-index-tick-bearer",)
    query = ("knowledge-search-local-bearer", "global", "PRIVATE_QUERY")
    memory = ("knowledge-memory-search-local-bearer", "chat:chat", "PRIVATE_QUERY")
    run = kb.terminal
    run(root, *enable, "anonymous")
    for args in (tick, query, memory):
        kb.invoke(root, *args, code=64)
        master, slave = kb.pty.openpty()
        try:
            proc = subprocess.run(kb.command(root, args, "local"), cwd=base, stdin=slave, stderr=slave,
                                  stdout=subprocess.PIPE, timeout=10)
            assert not kb.select.select([master], [], [], 0)[0]
            assert "bearer" in kb.check(proc.stdout, b"", proc.returncode, 1)["text"]
        finally:
            os.close(slave)
            os.close(master)
    run(root, *enable, "bearer")
    for args in (tick, query, memory):
        kb.protected(root, args[0].removesuffix("-bearer"), *args[1:])
        run(root, *args, response=b"no\n", code=1, contains=(b"embedding credential", b"bearer"))
    def rotate():
        with kb.catalog(root), kb.store(root) as db:
            kb.request(kb.sdk.dc_knowledge_vector_call, db, "local.configure", enabled=True,
                       port=int(port), wireModel="fixture", version="r1", requiresBearer=False, ipv6=False, dimensions=2)
    run(root, *query, code=69, during=rotate)
    assert not server.received and not record.exists()
    print("PASS both mode mismatches, non-TTY, decline and epoch change before lookup")
    run(root, *enable, "bearer")
    doc = "PRIVATE_TEXT harbor"
    kb.invoke(root, "--stdin", "knowledge-import", "book", "Book", "global", body=doc.encode())
    for mode in ("missing", "empty"):
        os.environ["KB_TEST_MODE"] = mode
        run(root, *tick, code=1)
        run(root, *query, code=1)
    assert not server.received and kb.invoke(root, "knowledge-index-status")["pending"] == 1
    os.environ["KB_TEST_MODE"] = "ok"
    server.status = 401
    run(root, *tick, code=1)
    assert kb.invoke(root, "knowledge-index-status")["pending"] == 1
    server.status = 200
    assert run(root, *tick)["step"] == "published"
    # 已有可检索文档时，凭据缺失也不能把纯词法命中当作受保护查询成功。
    os.environ["KB_TEST_MODE"] = "missing"
    run(root, query[0], "global", "harbor", code=1)
    assert kb.invoke(root, "knowledge-search", "global", "harbor")["rows"]
    os.environ["KB_TEST_MODE"] = "ok"
    server.status = 401
    run(root, *query, code=1)
    server.status = 200
    assert run(root, *query)["retrieval"] == "hybrid"
    statement = "sunset travel"
    kb.invoke(root, "--stdin", "knowledge-memory-add", "linked", "local", "fact", "chat:chat", body=statement.encode())
    run(root, "--revision", "1", "knowledge-memory-set", "linked", "confirmed")
    assert run(root, *tick)["step"] == "published"
    result = run(root, *memory)
    assert result["retrieval"] == "hybrid" and result["rows"][0]["id"] == "linked"
    assert server.received == [("/v1/embeddings", "Bearer PRIVATE_CREDENTIAL",
                                dict(model="fixture", input=body, encoding_format="float"))
                               for body in (doc, doc, "PRIVATE_QUERY", "PRIVATE_QUERY", statement, "PRIVATE_QUERY")]
    reads = record.read_bytes()
    assert reads == b"lookup\n" * 11
    run(root, *enable, "anonymous")
    assert run(root, "knowledge-search-local", "global", "PRIVATE_QUERY")["retrieval"] == "hybrid"
    assert record.read_bytes() == reads and len(server.received) == 7 and server.received[-1][1] is None
    print("PASS explicit anonymous reconfiguration sends no credential and performs no vault lookup")
    print("PASS missing/empty, 401 retention, document and memory hybrid, six authenticated requests without retry")


with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp).resolve()
    for key in ("HOME", "CFFIXED_USER_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME", "TMPDIR", "CLANG_MODULE_CACHE_PATH"):
        os.environ[key] = str(base)
    link(base)
    with http.server.HTTPServer(("127.0.0.1", 0), kb.EmbeddingStub) as server:
        server.received, server.status = [], 200
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            exercise(base, server)
        finally:
            server.shutdown()
            worker.join(5)
