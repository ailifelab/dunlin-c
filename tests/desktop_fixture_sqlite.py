"""Owned test SQL injection, isolated from the desktop's private SQLite on Linux.

Two different SQLite builds in one process cannot coordinate their Unix file
lock bookkeeping. A Python connection closing the same file can drop the C
library's locks. Run auxiliary SQL in its own process instead of changing the
production library's symbol visibility or weakening durability assertions.
"""
import base64,json,os,sqlite3 as _sqlite3,subprocess,sys,time

def _pack(v):
    if isinstance(v,bytes):return {'$bytes':base64.b64encode(v).decode('ascii')}
    if isinstance(v,(list,tuple)):return [_pack(x) for x in v]
    if isinstance(v,dict):return {k:_pack(x) for k,x in v.items()}
    return v

def _unpack(v):
    if isinstance(v,dict):
        if list(v)==['$bytes']:return base64.b64decode(v['$bytes'])
        return {k:_unpack(x) for k,x in v.items()}
    if isinstance(v,list):return [_unpack(x) for x in v]
    return v

class _Cursor:
    def __init__(self,connection):self.connection=connection;self.rows=[];self.rowcount=-1;self.lastrowid=None
    def _apply(self,result):
        self.rows=[tuple(x) for x in result['rows']];self.rowcount=result['rowcount'];self.lastrowid=result['lastrowid'];self.description=result['description'];return self
    def execute(self,sql,args=()):return self._apply(self.connection._call('execute',sql=sql,args=args))
    def executemany(self,sql,args):return self._apply(self.connection._call('executemany',sql=sql,args=list(args)))
    def fetchone(self):return self.rows.pop(0) if self.rows else None
    def fetchall(self):result=self.rows;self.rows=[];return result
    def fetchmany(self,size=1):result=self.rows[:size];self.rows=self.rows[size:];return result
    def __iter__(self):return iter(self.fetchall())
    def close(self):self.rows=[]

class _Connection:
    def __init__(self,*args,**kwargs):
        self.process=subprocess.Popen([sys.executable,'-B',os.path.abspath(__file__),'--sql-worker'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,universal_newlines=True,bufsize=1)
        try:self._call('connect',args=[str(args[0]),*args[1:]],kwargs=kwargs)
        except BaseException:self.close();raise
    def _call(self,op,**kw):
        if not self.process:raise _sqlite3.ProgrammingError('Cannot operate on a closed database.')
        self.process.stdin.write(json.dumps(_pack(dict(op=op,**kw)))+'\n');self.process.stdin.flush();line=self.process.stdout.readline()
        if not line:raise _sqlite3.DatabaseError('Owned SQLite fixture process ended unexpectedly')
        result=_unpack(json.loads(line))
        if 'error' in result:raise getattr(_sqlite3,result['error'],_sqlite3.DatabaseError)(result['message'])
        return result.get('data')
    def cursor(self):return _Cursor(self)
    def execute(self,sql,args=()):return self.cursor().execute(sql,args)
    def executemany(self,sql,args):return self.cursor().executemany(sql,args)
    def executescript(self,sql):self._call('script',sql=sql);return self.cursor()
    def commit(self):self._call('commit')
    def rollback(self):self._call('rollback')
    def iterdump(self):return iter(self._call('dump'))
    def create_function(self,name,narg,fn,**kwargs):
        if name not in ('dunlin_workspace_writer_v1','dunlin_attachment_writer_v1','unixepoch') or narg!=0:raise NotImplementedError('Only explicit owned fixture capabilities may cross the process boundary')
        self._call('function',name=name,value=None if name=='unixepoch' else fn())
    @property
    def in_transaction(self):return self._call('transaction')
    def __enter__(self):return self
    def __exit__(self,kind,*args):self.rollback() if kind else self.commit()
    def close(self):
        process=getattr(self,'process',None)
        if process is None:return
        self.process=None
        try:
            process.stdin.close();process.wait(timeout=3)
        except (BrokenPipeError,subprocess.TimeoutExpired):process.kill();process.wait()
        finally:process.stdout.close();process.stderr.close()
    def __del__(self):self.close()

class _IsolatedSQLite:
    def connect(self,*args,**kwargs):
        # macOS 的 Python 也可能自带另一版 SQLite。跨库关闭同一文件会释放进程的锁，
        # 使并发恢复时读取的 WAL 共享映射失效。辅助查询沿用独立进程和真实磁盘。
        if sys.platform=='darwin' or sys.platform.startswith('linux') or os.environ.get('DUNLIN_TEST_SQL_PROCESS')=='1':
            return _Connection(*args,**kwargs)
        return _sqlite3.connect(*args,**kwargs)
    def __getattr__(self,name):return getattr(_sqlite3,name)
isolated_sqlite=_IsolatedSQLite()

def connect(*args,**kwargs):
    db=isolated_sqlite.connect(*args,**kwargs)
    db.create_function('dunlin_workspace_writer_v1',0,lambda:1)
    return db

def _worker():
    db=None
    try:
        for line in sys.stdin:
            try:
                q=_unpack(json.loads(line));op=q['op'];result=None
                if op=='connect':
                    db=_sqlite3.connect(*q['args'],**q['kwargs'])
                    try:db.execute('SELECT unixepoch()').fetchone()
                    except _sqlite3.OperationalError:db.create_function('unixepoch',0,lambda:int(time.time()))
                elif op in ('execute','executemany'):
                    cursor=getattr(db,op)(q['sql'],q['args']);result=dict(rows=cursor.fetchall(),rowcount=cursor.rowcount,lastrowid=cursor.lastrowid,description=cursor.description)
                elif op=='script':db.executescript(q['sql'])
                elif op in ('commit','rollback'):getattr(db,op)()
                elif op=='dump':result=list(db.iterdump())
                elif op=='transaction':result=db.in_transaction
                elif op=='function':
                    name=q['name'];value=q['value'];db.create_function(name,0,(lambda:int(time.time())) if name=='unixepoch' else (lambda value=value:value))
                else:raise ValueError('Unsupported fixture operation')
                reply={'data':result}
            except Exception as e:reply={'error':type(e).__name__,'message':str(e)}
            print(json.dumps(_pack(reply)),flush=True)
    finally:
        if db is not None:db.close()
if __name__=='__main__':
    assert sys.argv[1:]==['--sql-worker'];_worker()
