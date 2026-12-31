"""按 mac2 的零模型请求边界核对双向凭据与额度，只跑生成前的拒绝。"""
from pathlib import Path
import tempfile
from probes import Trial, official, work


def run(case):
    kind = case.kind
    case.prepare()
    snapshot = case.registry()
    if kind != "solo":
        value = case.probe("check", effects="")
        assert value["credential"] == ("not_required" if kind == "none" else "available")
    case.gui("check", effects="")
    if kind == "none":
        case.probe("usage",code=1,effects="")
        case.gui("deny-usage",effects="")
    else:
        failures = {401:"denied",403:"denied",429:"rate limit",0:"no usage response"}
        for status in [200, *failures, 200]:
            answer = case.probe("usage", code=int(status!=200), status=status, effects="Q")
            if status in failures:
                assert failures[status] in answer["text"]
            elif kind == "kimi":
                assert answer["usage"]["windows"][0]["remainingPercent"] == 75
            else:
                balance = answer["usage"]["balances"][0]
                assert balance["amount"] == {"api":"37","solo":"38","deepseek":"39"}[kind]
                assert balance["currency"]=="CNY"
                if kind=="solo":
                    assert answer["modelID"]=="solo"
            case.gui("usage", status=status, effects="Q")
            assert case.registry() == snapshot
        if kind in official:
            case.gui("mismatch", effects="")
            case.seed(kind, "B")
            denial = {}
        else:
            denial = dict(vault="locked")
        case.gui("blocked", effects="", **denial)
        case.probe("usage", code=1, effects="", **denial)
        case.gui("deny-usage", effects="", **denial)
        if kind != "solo":
            case.probe("check", code=1, effects="", **denial)
            case.probe("test", code=1, effects="", **denial)
            case.gui("deny-test", effects="", **denial)
    assert "P" not in case.events() and case.registry()==snapshot
    case.assert_clean()
    print("PASS", kind, "usage callbacks",case.events().count("Q"),"model requests 0, no changes")


if __name__=="__main__":
    for mode in ("api","none","solo","kimi","deepseek"):
        with tempfile.TemporaryDirectory(dir=work/"tmp",prefix="dl-accounts-") as base:
            run(Trial(Path(base),mode))
