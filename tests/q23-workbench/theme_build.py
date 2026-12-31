"""在已核对的离屏组合源里加专用发布者页，复用原包动态库。"""
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parent))
import mac2

mac2.check()
t, q = mac2.t, mac2.q
src = q/"Offscreen.swift"
assert mac2.digest(src)=="060f90792dd28c971eec0b5edb7fcfeb9bc2dac2d0061e4e8747265f47683f92"
snippet = (t/"Theme.swift").read_text()
swift = src.read_text()
mark = 'case "web": return testWeb(step,store)'
assert swift.count(mark)==1
combined = swift.replace(mark,mark+'\n        case "theme-web","theme-read": return mac2Theme(action,store)')+"\n"+snippet
path = q/"Publisher.swift"
with path.open("x") as f:
    f.write(combined)
mac2.target = q/"publisher-debug"
mac2.build(path)
