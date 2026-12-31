"""macOS 隔离测试。逐项比较预览和实际选择器，不向模型请求语义摘要。"""
import ctypes as C
import json
import os
import sqlite3
import sys
import re
from contextlib import closing
from macos_memory_recent import BASE, SDK, PIN, POLICY, Host, digest, prepare, report, seed, message


class Views(C.Structure):
    _fields_=[("full",C.c_void_p),("protected_view",C.c_void_p),("lower_bound_only",C.c_int)]


def history(root):
    path=root/"state"/"conversations.sqlite"
    with closing(sqlite3.connect(path.as_uri()+"?mode=ro",uri=True)) as db:
        data,=db.execute("SELECT state FROM chats WHERE id='owned'").fetchone()
    return [message("system","只允许本地只读核对。")]+json.loads(data)["messages"]+[message("user","继续核对原始记录。")]


class Observe:
    def __init__(self,host,wire):
        p,s,n=C.c_void_p,C.c_char_p,C.c_size_t
        self.h=host
        self.lib=host.sdk
        for func,args,r in [
          ("dunlin_json_parse",[s,n],p),
          ("json_object_new_uint64",[C.c_uint64],p),
          ("json_object_object_add",[p,s,p],C.c_int),
          ("json_object_to_json_string_ext",[p,C.c_int],s),
          ("json_object_put",[p],C.c_int),
          ("dc_compactor_open",[p,s,p,C.c_int,p,s,n],p),
          ("dc_compactor_close",[p],None),
          ("dc_compactor_preview_views",[p,s,p,p,p,p,s,n],p),
          ("dc_compactor_request_views",[p,p,p,s,n],C.c_int),
          ("dc_compactor_views_release",[p],None),
          ("dc_context_text_tokens",[p],n),
          ("dc_context_tool_tokens",[p],n)]:
            f=getattr(self.lib,func)
            f.restype,f.argtypes=r,args
        self.original=wire
        self.wire=self.encode(wire)
        self.tools=self.encode(host.call("schema"))
        self.schema=self.lib.dc_context_tool_tokens(self.tools)
        self.full=self.lib.dc_context_text_tokens(self.wire)
        assert self.schema==1290 and self.full==10620

    def close(self):
        self.lib.json_object_put(self.tools)
        self.lib.json_object_put(self.wire)

    def encode(self,obj):
        raw=json.dumps(obj,ensure_ascii=False,separators=(",",":")).encode()
        data=self.lib.dunlin_json_parse(raw,len(raw))
        assert data
        return data

    def decode(self,obj):
        return json.loads(self.lib.json_object_to_json_string_ext(obj,0))

    def describe(self,views):
        assert self.decode(views.full)==self.original
        protected=self.decode(views.protected_view)
        return dict(count=len(protected),lower_bound=bool(views.lower_bound_only),
                    input=self.lib.dc_context_text_tokens(views.protected_view)+self.schema,
                    hash=digest(self.lib.json_object_to_json_string_ext(views.protected_view,0)))

    def measure(self,cfg):
        if cfg["selectedLimit"]==2**63:
            # 外层解析器已拒绝溢出的 JSON。另从 C 接口直接传入无符号数验证内层边界。
            packet=json.dumps(cfg).encode()
            assert not self.lib.dunlin_json_parse(packet,len(packet))
            policy=self.encode(dict(cfg,selectedLimit=0))
            assert not self.lib.json_object_object_add(policy,b"selectedLimit",self.lib.json_object_new_uint64(2**63))
        else:
            policy=self.encode(cfg)
        arguments=(self.h.store,b"owned",policy)
        out=dict(policy=cfg)
        v=Views()
        raw_error=C.create_string_buffer(512)
        data=self.lib.dc_compactor_preview_views(*arguments,self.wire,self.tools,C.byref(v),raw_error,len(raw_error))
        if data:
            out["preview"]=self.decode(data)
            out["planned"]=self.describe(v)
            self.lib.dc_compactor_views_release(C.byref(v))
            self.lib.json_object_put(data)
        if raw_error.value:
            out["preview_error"]=raw_error.value.decode()
        live_error=C.create_string_buffer(512)
        c=self.lib.dc_compactor_open(*arguments,0,None,live_error,len(live_error))
        if c:
            try:
                ready=self.lib.dc_compactor_request_views(c,self.wire,C.byref(v),live_error,len(live_error))
                assert ready==1
                out["selected"]=self.describe(v)
                self.lib.dc_compactor_views_release(C.byref(v))
            finally:
                self.lib.dc_compactor_close(c)
        if live_error.value:
            out["selected_error"]=live_error.value.decode()
        assert self.decode(policy)==cfg and self.decode(self.wire)==self.original
        self.lib.json_object_put(policy)
        return out


def ratio(strategy,window,**settings):
    params=dict(POLICY,strategy=strategy,selectedLimit=window,threshold=.8,retainRatio=.16,headroomTokens=65536)
    del params["retainTurns"]
    params.update(settings)
    return params


def compare_case(observer,policy,errors):
    row=observer.measure(policy)
    report(row)
    selected=row.get("selected")
    planned=row.get("planned")
    data=row.get("preview")
    if selected!=planned or not data:
        errors.append([policy,"mismatched"])
        return
    assert data["available"] and data["toolCount"]==len(observer.decode(observer.tools))
    assert data["fullInput"]==observer.schema+observer.full
    assert data["protectedInput"]==planned["input"] and "preview_error" not in row
    assert data["minimumWindow"]==data["protectedInput"]+data["protocolReserve"]+data["outputReserve"]+1
    assert data["selectedWindow"]==(policy["selectedLimit"] or 32768)
    assert data["requiresSummary"]==planned["lower_bound"]
    assert data["requiresSummary"]==(policy["automatic"] and policy["strategy"]=="semantic")
    allowed=min(data["selectedWindow"]-256,policy.get("inputLimit",32768))-128
    assert data["canFit"]==(data["protectedInput"]<allowed)
    if "retainRatio" in policy and policy["automatic"] and policy["selectedLimit"] in (4096,5184,8192):
        assert data["protectedInput"]==(3627 if data["requiresSummary"] else 3644)


def boundaries(h,inspector,errors):
    for strategy in ("recent","semantic"):
        minimum=4012 if strategy=="semantic" else 4029
        for limit in (2048,minimum-1,minimum,4096,5184,8192,0,32768):
            compare_case(inspector,ratio(strategy,limit),errors)
        for mode in (dict(POLICY,strategy=strategy,retainTurns=1),
                     dict(POLICY,strategy=strategy,retainTurns=2),
                     dict(POLICY,strategy=strategy,retainTokens=0,headroomTokens=65536),
                     ratio(strategy,4096,inputLimit=1024),
                     ratio(strategy,4096,automatic=False)):
            compare_case(inspector,mode,errors)
        for limit in (384,385,386,32769):
            row=inspector.measure(ratio(strategy,limit))
            report(row)
            data=row["preview"]
            assert not data["canFit"] and data["selectedWindow"]==limit and "selected" not in row
            assert data["minimumWindow"]>limit or limit>data["maximumWindow"]
            if not row.get("selected_error") or data.get("reason")!=row["selected_error"]:
                errors.append([strategy,limit,"hidden_error"])
        for choice in (-1,4096.0,"4096",2**63):
            row=inspector.measure(ratio(strategy,choice))
            report(row)
            assert row.get("preview_error") and "preview" not in row
        for bad in (dict(retainTokens=12),dict(retainRatio=.9),dict(summaryOutput=0),
                    dict(reinclude=dict(record=1,digests=["4:"+"0"*64]))):
            row=inspector.measure(ratio(strategy,4096,**bad))
            report(row)
            assert "preview" not in row and row["preview_error"]==row["selected_error"]
        # 关闭自动压缩且当前输入不可容纳时，错误策略也必须拒绝，不能偷用大窗口。
        for limit,output in ((4096,4200),(16384,17000)):
            row=inspector.measure(ratio(strategy,limit,summaryOutput=output))
            report(row)
            if "preview" in row:
                if row["preview"]["canFit"] or row["preview"].get("reason")!=row["selected_error"]:
                    errors.append([strategy,limit,"invalid_output"])
            else:
                assert row["preview_error"]==row["selected_error"]
    invalid=inspector.measure(ratio("invalid",4096))
    assert "preview" not in invalid and invalid["preview_error"]==invalid["selected_error"]
    report(invalid)


def actual(h):
    # 只调用 recent，任何 semantic 预览都不进入投影服务。
    for window in (4096,5184,8192):
        projected=h.call("project",settings=ratio("recent",window))
        assert projected["status"]==0 and projected["after"]+projected["schema"]==3644
        assert len(projected["messages"])==8
        assert projected["messages"][2]["tool_calls"][0]["id"]=="read-7"
        assert projected["messages"][3]["tool_call_id"]=="read-7"
        report(dict(stage="actual",window=window,tokens=projected["after"],schema=projected["schema"],
                    history_hash=digest(json.dumps(projected["messages"],sort_keys=True,ensure_ascii=False))))
    for params in (ratio("recent",2048),ratio("recent",4096,inputLimit=1024),
                   ratio("recent",4096,automatic=False)):
        projected=h.call("project",settings=params)
        report(dict(stage="actual_rejection",settings=params,out=projected))
        assert projected["status"]==7 and not projected.get("messages")


def main():
    assert __debug__ and sys.platform=="darwin" and digest(SDK.read_bytes())==PIN
    assert len(sys.argv)==2 and re.fullmatch(r"[a-zA-Z0-9_-]+",sys.argv[1])
    root=BASE/sys.argv[1]
    prepare(root)
    h=Host(root)
    try:
        seed(h)
    finally:
        h.close()
    h=Host(root)
    try:
        saved=h.records()
        obj=Observe(h,history(root))
        errors=[]
        try:
            for strategy in ("recent","semantic"):
                for limit in (4096,5184,8192,0,32768):
                    row=obj.measure(ratio(strategy,limit))
                    report(row)
                    if row.get("selected")!=row.get("planned"):
                        errors.append((strategy,limit))
            boundaries(h,obj,errors)
        finally:
            obj.close()
        assert h.records()==saved
        actual(h)
        report(dict(stage="comparison",mismatches=errors,sdk=PIN))
        assert not errors,errors
    finally:
        h.close()


if __name__=="__main__":
    main()
