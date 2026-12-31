"""只跑计划草稿和审阅分支，排除目标和其余宿主动作。"""
import sys,tempfile
from pathlib import Path
sys.path.insert(0,str(Path('tests').resolve()))
from cli_desktop_plans import Suite,plans
with tempfile.TemporaryDirectory() as temp:
    plans(Suite(Path(temp).resolve()))
