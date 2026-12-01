#!/usr/bin/env python3
"""Development fixture contracts, not DUNLIN runtime coverage."""
import os,pathlib,tempfile,unittest
os.environ['DUNLIN_TEST_SQL_PROCESS']='1'
from desktop_fixture_sqlite import isolated_sqlite as sql,connect
class Fixture(unittest.TestCase):
 def test_transactions_errors_and_bytes(self):
  with tempfile.TemporaryDirectory() as t:
   p=pathlib.Path(t)/'owned.sqlite';a=connect(p);b=sql.connect(p,timeout=0)
   try:
    self.assertNotEqual(a.process.pid,os.getpid());a.execute('CREATE TABLE values_test(id INTEGER PRIMARY KEY,value BLOB)');a.commit()
    a.execute('INSERT INTO values_test(value) VALUES(?)',(b'\x00\xff',));self.assertTrue(a.in_transaction)
    self.assertEqual(b.execute('SELECT count(*) FROM values_test').fetchone(),(0,))
    with self.assertRaises(sql.OperationalError):b.execute('INSERT INTO values_test(value) VALUES(?)',(b'locked',))
    a.rollback();self.assertEqual(a.execute('SELECT count(*) FROM values_test').fetchone(),(0,))
    a.executemany('INSERT INTO values_test(value) VALUES(?)',[(b'\x00\xff',),(b'other',)]);a.commit()
    self.assertEqual(b.execute('SELECT value FROM values_test ORDER BY id').fetchall(),[(b'\x00\xff',),(b'other',)])
    self.assertEqual(a.execute('SELECT dunlin_workspace_writer_v1()').fetchone(),(1,))
    with self.assertRaises(sql.OperationalError):b.execute('SELECT dunlin_workspace_writer_v1()')
    self.assertIn('values_test','\n'.join(b.iterdump()))
    with self.assertRaises(sql.OperationalError):a.execute('SELECT missing_column FROM values_test')
   finally:a.close();b.close()
 def test_context_rollback(self):
  with tempfile.TemporaryDirectory() as t:
   a=connect(pathlib.Path(t)/'owned.sqlite');a.execute('CREATE TABLE item(value TEXT)');a.commit()
   try:
    with self.assertRaises(ValueError):
     with a:a.execute("INSERT INTO item VALUES('rollback')");raise ValueError('owned')
    self.assertEqual(a.execute('SELECT count(*) FROM item').fetchone(),(0,))
   finally:a.close()
if __name__=='__main__':unittest.main()
