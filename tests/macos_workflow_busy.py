"""在固定、可计量的 CPU 负载下运行原生工作流原始入口，不修改时限和用例。"""
from pathlib import Path
import hashlib
import os
import platform
import subprocess
import sys
import threading
import time

if not __debug__ or platform.system() != 'Darwin' or platform.machine() != 'arm64':
    raise SystemExit('只用于 macOS arm64 原生验收')

here = Path(__file__).resolve().parent
count = min(os.cpu_count(), 12)
limit = 180
end = threading.Event()
ready = threading.Barrier(count + 1, timeout=8)
cpu = [0.0] * count
stop = time.monotonic() + limit

def busy(slot):
    # 每个线程只读自己的 1 MiB 合成块，不修改系统调度或访问产品数据。
    block = bytes([slot]) * 1048576
    digest = hashlib.sha256(block).digest()
    ready.wait()
    while not end.is_set() and time.monotonic() < stop:
        assert hashlib.sha256(block).digest() == digest
        cpu[slot] = time.thread_time()

def run():
    start = time.monotonic()
    last = start
    prior = time.process_time()
    rc = 0
    for entry in ('desktop_workflow_agents.py', 'macos_workflow_parallel.py'):
        command = [sys.executable, '-Bu', str(here / entry), *sys.argv[1:4]]
        print('RUN', entry, flush=True)
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True) as p:
            for line in p.stdout:
                now = time.monotonic()
                if now - last >= 1 or 'timeout' in line or 'budget' in line:
                    cost = time.process_time()
                    print('LOAD', round(now - start, 3), round((cost - prior) / (now - last), 2),
                          'cores', round(os.getloadavg()[0], 2), 'one-minute', flush=True)
                    last = now
                    prior = cost
                print(line.rstrip(), flush=True)
            code = p.wait()
            print(entry, 'exit', code, flush=True)
            if code: rc = 1
    elapsed = time.monotonic() - start
    print('load-threads', count, 'seconds', round(elapsed, 2), 'mean-occupied-cores',
          round(sum(cpu) / elapsed, 2), 'individual-seconds', [round(x, 1) for x in cpu], flush=True)
    assert time.monotonic() < stop and all(x > 0 for x in cpu)
    return rc

if __name__ == '__main__':
    assert len(sys.argv) == 4
    workers = [threading.Thread(target=busy, args=(n,), daemon=True) for n in range(count)]
    for w in workers: w.start()
    try:
        ready.wait()
        time.sleep(1)
        raise SystemExit(run())
    finally:
        end.set()
        for w in workers: w.join(4)
        assert not any(w.is_alive() for w in workers)
