"""Known-bad metadata exercises; these are not DSH runtime acceptance tests."""
import copy,importlib.util,json,pathlib,tempfile,unittest
ROOT=pathlib.Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('gate',ROOT/'scripts/check_dsh_behavior.py');gate=importlib.util.module_from_spec(spec);spec.loader.exec_module(gate)
class GateTests(unittest.TestCase):
 @classmethod
 def setUpClass(cls):cls.original=json.loads((ROOT/'validation/dsh-behavior.json').read_text())
 def setUp(self):self.d=copy.deepcopy(self.original)
 def passed(self):return next(f for e in self.d['entries'] for f in e['required_facets'] if f['status']=='pass')
 def reject(self):
  with self.assertRaises(gate.ContractError):gate.check(self.d)
 def test_current_is_incomplete(self):self.assertFalse(gate.check(self.d)['ready'])
 def test_narrow_selected_scope(self):self.assertTrue(gate.check(self.d,only=[self.passed()['id']])['ready'])
 def test_unselected_input_hash_does_not_block_selection(self):
  passed=[f for e in self.d['entries'] for f in e['required_facets'] if f['status']=='pass']
  selected,unselected=passed[:2]
  unselected['dunlin_inputs'][0]['sha256']='0'*64
  self.assertTrue(gate.check(self.d,only=[selected['id']])['ready'])
  with self.assertRaises(gate.ContractError):gate.check(self.d,only=[unselected['id']])
  self.reject()
 def test_missing_inventory_item(self):self.d['entries'].pop();self.reject()
 def test_duplicate_item(self):self.d['entries'].append(copy.deepcopy(self.d['entries'][0]));self.reject()
 def test_false_aggregate(self):self.d['entries'][0]['parity_status']='pass';self.reject()
 def test_baseline_change(self):self.d['baseline']['commit']='0'*40;self.reject()
 def test_missing_input_identity(self):self.passed()['dunlin_inputs']=[];self.reject()
 def test_changed_input_identity(self):self.passed()['dunlin_inputs'][0]['sha256']='0'*64;self.reject()
 def test_empty_evidence(self):self.passed()['evidence']=[];self.reject()
 def test_unbound_comparison(self):self.passed()['comparison']['actual']='docs/baseline.md';self.reject()
 def test_unknown_selection(self):
  with self.assertRaises(gate.ContractError):gate.check(self.d,only=['not-a-facet'])
 def test_ungrounded_exclusion(self):self.d['entries'][0]['required_facets'][0]['status']='not_applicable';self.reject()
 def test_traces_empty_duplicate_mismatch(self):
  with tempfile.TemporaryDirectory() as td:
   root=pathlib.Path(td);comparison={n:n+'.jsonl' for n in ['inputs','reference','actual']}
   def write(name,rows):(root/comparison[name]).write_text(''.join(json.dumps(x)+'\n' for x in rows))
   for name in comparison:write(name,[dict(id='one',accepted=True,value=1)])
   self.assertEqual(gate.traces_match(root,comparison),1)
   for rows in [[],[dict(id='one',accepted=True),dict(id='one',accepted=True)],[dict(id='other',accepted=True)],[dict(id='one',accepted=True,value=2)],[dict(id='one',accepted='yes',value=1)]]:
    write('actual',rows)
    with self.assertRaises(gate.ContractError):gate.traces_match(root,comparison)
 def test_traces_allow_unicode_separators_in_string_values(self):
  with tempfile.TemporaryDirectory() as td:
   root=pathlib.Path(td)
   comparison={name:name+'.jsonl' for name in ('inputs','reference','actual')}
   lines=[dict(id='one',accepted=True,value='a\u2028b\u2029c'),
          dict(id='two',accepted=False)]
   for filename in comparison.values():
    (root/filename).write_text(''.join(json.dumps(row,ensure_ascii=False)+'\n' for row in lines),encoding='utf-8')
   self.assertEqual(gate.traces_match(root,comparison),2)
if __name__=='__main__':unittest.main()
