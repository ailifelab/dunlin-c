"""按主线生成的原始就绪记录核对原位程序及独立测试库，拒绝跨包混用。"""
import hashlib
from pathlib import Path


def verify(cli, library):
    repo = Path(__file__).resolve().parents[2]
    ready = repo / "reports/q23/lead"
    contents = cli.parents[1]
    expected = {"MacOS/Dunlin Copilot", "MacOS/Dunlin Copilot.debug.dylib", "MacOS/dunlin",
                "Helpers/Dunlin Command.app/Contents/MacOS/dunlin"}
    assert cli.is_absolute() and cli == contents / "MacOS/dunlin"
    assert contents.parts[-2:] == ("Dunlin Copilot.app", "Contents")
    lines = (ready / "mac3.ready").read_text().splitlines()
    assert "** BUILD SUCCEEDED **" in lines
    records = dict((name, key) for key, name in (s.split("  ", 1) for s in lines if s[64:66] == "  "))
    assert set(records) == expected

    def check(path, digest):
        assert path.resolve(strict=True) == path
        with path.open("rb") as stream:
            assert hashlib.file_digest(stream, "sha256").hexdigest() == digest, path

    for name, digest in records.items():
        check(contents / name, digest)
    if library != cli.with_name("Dunlin Copilot.debug.dylib"):
        digest, name = (ready / "sdk5.ready").read_text().split()
        assert name == "build/q23-e/libdunlin-test.dylib" and library == repo / name
        check(library, digest)
