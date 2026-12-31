"""补跑两个现有工作区入口中本轮尚未覆盖的当前行为，排除仅复现旧版的 partial。"""
from run import cli,sdk,launch
import sys
assert sys.platform=="darwin" and __debug__
codes=[launch("cli_desktop_workspace","expanded",[cli,sdk,"edits","unbound","atomic"]),
       launch("cli_desktop_workspace_plus","expanded",[cli,sdk,"ws_edit","ws_session_removal","ws_delete_batch"])]
sys.exit(int(any(codes)))
