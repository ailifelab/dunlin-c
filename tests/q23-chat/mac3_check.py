"""按实际输出复核 mac3 双端验收。原始日志和被测哈希应先用报告清单检查。"""
import hashlib
import re
import sys
from pathlib import Path

run = Path("reports/q23/chat/mac3") / sys.argv[1]
assert sys.flags.optimize == 0

def log(name):
    value = (run/name).read_text()
    assert not any(bad in value for bad in ("Traceback (most recent call last)", "FAIL ", "AssertionError", "TIMEOUT ")), name
    return value

def require(text, *markers):
    for marker in markers:
        assert marker in text, marker

def count(text, marker, n):
    found = sum(line.startswith(marker) for line in text.splitlines())
    assert found == n, (marker, found, n)

def verify(path):
    for line in path.read_text().splitlines():
        digest, name = line.split("  ", 1)
        assert hashlib.sha256(Path(name).read_bytes()).hexdigest() == digest, name

verify(run/"inputs.sha256")
verify(run/"binaries.sha256")
pins = (run/"binaries.sha256").read_text().splitlines()
assert len(pins) == 5
main = log("run.log")
assert main.endswith("exit=0\n")
for entry in ("mac3", "sdk5"):
    for raw in Path("reports/q23/lead/"+entry+".ready").read_text().splitlines():
        if re.match("^[0-9a-f]{64}  ", raw):
            sha, path = raw.split("  ", 1)
            count(main, path+": OK", 7)
            if not path.startswith("Helpers/"):
                assert any(p.startswith(sha+"  ") and p.endswith(path) for p in pins), path
for line in pins:
    count(main, line, 7)
print("PASS ready fingerprints at seven checkpoints, input and binary hashes")

for name, expected in {"plans":3, "private":5, "attachments":12, "delivery":4, "live":8}.items():
    value = log("mac3-"+name+".log")
    for line in pins:
        count(value, line, 2)
    count(value, "exit=0", 1)
    count(value, "PASS ", expected)
    print("PASS CLI",name,expected)

host = log("mac3-host.log")
for line in pins:
    count(host, line, 2)
count(host, "SCENARIO ", 15)
assert set(re.findall(r"^SCENARIO (.+)$", host, re.M)) == set(
    "plans manual pending live mode restore files queue image only multi freeze cli_image cli_only cli_multi".split())
require(host, "PASS C01 same-name", "attachment_selection_changed", "PASS C02 receipt",
        "PASS pending preserved", "PASS pending Mac", "PASS pending CLI",
        "PASS persisted live calls 4 users ['INITIAL_live', 'MAC_STEER', 'CLI_EDIT', 'MAC_FIFO']",
        "PASS persisted freeze calls 2", "MODE true true 1 # Deferred Q23 1",
        "PASS C06 CLI restored draft in Mac # Restore 3")
count(host, "PNG exact bytes 28a0e050", 4)
count(host, "PASS bundled CLI", 3)
count(host, "PASS independent denial", 2)
count(host, "PASS ", 30)
print("PASS mac3 host 15 scenarios, 4 exact images, 2 separate tool denials")
restore = log("fix/mac3.log")
assert restore.endswith("exit=0\n")
require(restore, "RESTORED returned 1", "RESTORED approved 1")
count(restore, "PAGE 20 2 1", 2)
count(restore, "REJECT ", 20)
count(restore, "PASS offscreen panel and production confirmation handler, unchanged pending 24", 2)
count(restore, "PASS CLI persisted new revision", 2)
print("PASS two restore paths, 20 rejections, pending preserved")
for name in ("online", "ordinary"):
    value=log(name+".log")
    assert value.endswith("exit=0\n")
    require(value, 'HELD ["LATER", "INSERT"]', 'PASS delivered ["START", "INSERT", "LATER"]',
            "PASS reopened and switched a b a", "PASS reopen late refusal and committed retry",
            "PASS exactly three model steps")
    count(value, "MODEL ", 3)
    if name=="online":
        require(value,"STEP MODE [False, True, True]","PASS Mac plan status active false wanted true revision 1")
        count(value,"PASS Mac plan status active true wanted true revision 1",2)
    print("PASS reverse",name,"three requests across restart")
