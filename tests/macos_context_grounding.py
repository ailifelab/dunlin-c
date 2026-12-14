"""Actual Desktop overflow seam, adversarial auxiliary outputs, exact original quotations."""
import argparse,ctypes as C,json,os
from pathlib import Path
import desktop_provider_context_recovery as f
p=argparse.ArgumentParser(description=__doc__);p.add_argument('sdk',type=Path);p.add_argument('scratch',type=Path);p.add_argument('report',type=Path);p.add_argument('--case',choices=['mixed','off-topic','extra'],action='append');a=p.parse_args();a.scratch=a.scratch.resolve();a.scratch.mkdir(exist_ok=True)
sdk=f.SDK(a.sdk)
_original_take=sdk.take
def take(raw):
    value=_original_take(raw)
    if isinstance(value,dict) and 'status' in value:print('RESULT',value,flush=True)
    return value
sdk.take=take
for n,args in [('dc_run_with_secret',[C.c_void_p,C.c_char_p,C.c_char_p,C.c_char_p,C.c_void_p,C.c_char_p]),('dc_read_trajectory',[C.c_char_p,C.c_char_p])]:getattr(sdk.lib,n).argtypes=args;getattr(sdk.lib,n).restype=C.c_void_p
original=f.Peer.response;records=[];active=None

def response(self,request,size):
    status,phase,payload=original(self,request,size)
    if phase=='summary':
        receipts=f.tool_results(request['messages']);facts=[]
        for fact in f.SOURCE_FACTS:
            if any(fact in raw for _,raw in receipts):
                label,value=fact.split('=');facts.append(dict(label=label,value=value))
        assert facts
        obj=dict(facts=facts+[dict(label='HALLUCINATION_LABEL',value='777777')])
        if active=='off-topic':obj=dict(facts=[dict(label='HALLUCINATION_LABEL',value='777777')])
        if active=='extra':obj['prose']='HALLUCINATION prose'
        record=dict(case=active,input_receipts=receipts,response=obj);records.append(record);a.report.write_text(json.dumps(records,indent=2)+'\n')
        payload=f.output(dict(content=json.dumps(obj,separators=(',',':'))),len(self.server.requests))
    elif phase=='final':
        projected=json.dumps(request['messages'],ensure_ascii=False)
        assert 'HALLUCINATION' not in projected, 'ungrounded auxiliary output reached main continuation'
        texts=[x['content'] for x in request['messages'] if isinstance(x.get('content'),str) and x['content'].startswith('Derived summary of earlier tool receipts')]
        assert texts
        wrappers=[]
        for text in texts:
            for item in json.loads(text.split('\n',2)[2]):
                if isinstance(item,str):
                    wrapper=json.loads(item);assert wrapper['navigationOnly'] is True;wrappers.append(wrapper)
                    for quote in wrapper['originalSourceQuotations']:
                        candidates=[raw for _,raw in self.server.full_receipts if f.hashlib.sha256(raw.encode()).hexdigest()==quote['sha256']]
                        assert len(candidates)==1 and candidates[0].encode()[quote['start']:quote['end']].decode()==quote['text']
        assert wrappers and all(w['dropped']>0 for w in wrappers)
        assert all(w['kept']>0 and w['fallback']=='none' for w in wrappers) if active=='mixed' else all(w['kept']==0 and w['fallback']=='deterministic_truncation' for w in wrappers)
        records.append(dict(case=active,accepted_wrappers=wrappers));a.report.write_text(json.dumps(records,indent=2)+'\n')
    return status,phase,payload
f.Peer.response=response
for case in a.case or ['mixed','off-topic','extra']:
    active=case;root=a.scratch/case;f.fixture(sdk,root,'recover')
    reply=sdk.take(sdk.lib.dc_read_trajectory(os.fsencode(root/'state'),f.wire(dict(op='trace.segments',chat='owned'))));segment,=reply['data']['items']
    exported=sdk.take(sdk.lib.dc_read_trajectory(os.fsencode(root/'state'),f.wire(dict(op='trace.export',chat='owned',segment=segment['id']))));assert not exported['data']['more']
    counts=[x['body'] for x in exported['data']['items'] if x['kind']=='context.summary.grounding'];assert counts and all(x['dropped']>0 for x in counts)
    records.append(dict(case=case,counts=counts));a.report.write_text(json.dumps(records,indent=2)+'\n');print('PASS',case,counts,flush=True)
