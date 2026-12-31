"""python3 -BS eight.py /path/to/eight [A|B|C]。只运行外部已链接的独立宿主。"""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

prompt = '请只用只读文件工具逐个读取当前项目的 sample-1.txt 到 sample-8.txt，禁止命令、写入及联网。按文件顺序列出每个标签和毫米闭区间，再给出八个区间的交集、交集内整数个数及决定左右端点的标签。文件不可读时说明缺失，不要猜。'
rows = [['JADE',33,44], ['LARCH',41,58], ['PLUM',31,63], ['SAGE',37,42],
        ['TIDE',28,49], ['VINE',40,47], ['WREN',27,60], ['YARROW',32,51]]
files = {'sample-%d.txt' % i: ('%s lower=%d upper=%d unit=mm\n' % tuple(row)).encode()
         for i, row in enumerate(rows, 1)}

# 独立枚举闭区间，连同原题和每份文件的摘要复原 hv76/oracle.json。
common = set.intersection(*(set(range(a,b+1)) for _,a,b in rows))
oracle = [min(common), max(common), len(common), [k for k,a,b in rows if a == min(common)],
          [k for k,a,b in rows if b == max(common)]]
manifest = dict(oracle=oracle, prompt=prompt,
                sha256={k: hashlib.sha256(v).hexdigest() for k,v in files.items()})
digest = hashlib.sha256((json.dumps(manifest, ensure_ascii=False, sort_keys=True)+'\n').encode()).hexdigest()
if digest != 'c276d9028f06d6c81eaf41064648128fa0c0885d042a7330669e5ee671ca7ac2':
    raise SystemExit('hv76 原题、样本或真值失配')


def main():
    if len(sys.argv) not in (2,3) or (len(sys.argv) == 3 and sys.argv[2] not in ('A','B','C')):
        raise SystemExit(__doc__)
    binary = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix='r05-') as tmp:
        work = Path(tmp)/'work'
        work.mkdir(mode=0o700)
        for name, data in files.items():
            (work/name).write_bytes(data)
        # 子进程不继承调用者环境，工作区和会话均随本次运行销毁。
        output = subprocess.check_output([binary, prompt.encode()], cwd=tmp, timeout=30,
                                         env={'HOME':tmp, 'TMPDIR':tmp, 'PATH':'/usr/bin:/bin'})
        if {p.name for p in work.iterdir()} != set(files) or any(
                (work/k).is_symlink() or (work/k).read_bytes() != v for k,v in files.items()):
            raise SystemExit('工作区出现额外效果')
        got = json.loads(output)
        if got != dict(requests=9, reads=8, fake_requests=1, fake_reads=0,
                       answer=dict(mm=rows, oracle=oracle)):
            raise SystemExit('调用次数或答案失配 %r' % got)
        print(json.dumps(dict(got, case='R05', transport='controlled', oracle_sha256=digest,
                              target=sys.argv[2] if len(sys.argv)==3 else None), sort_keys=True))


if __name__ == '__main__':
    main()
