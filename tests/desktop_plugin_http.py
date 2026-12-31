import base64
import gzip
import json
import time


def plugin_http(command, url, method, body):
    # 路由可能先返回句柄。只轮询原请求，避免重复执行有副作用的操作。
    response = command('http', dict(url=url, method=method, body=body or {}, acceptGzip=True))
    if 'pendingHandle' in response:
        handle = response['pendingHandle']
        deadline = time.monotonic() + 30
        try:
            while True:
                pending = command('http.pending', dict(id=handle))
                if pending['ready']:
                    response = pending['response']
                    break
                if time.monotonic() >= deadline:
                    raise TimeoutError(url)
                time.sleep(0.05)
        finally:
            command('http.pending', dict(id=handle, release=True))
    if 'bodyHandle' in response:
        handle = response['bodyHandle']
        data = bytearray()
        try:
            for offset in range(0, response['bytes'], 98304):
                chunk = command('http.body', dict(id=handle, offset=offset))
                data.extend(base64.b64decode(chunk['base64'], validate=True))
            assert len(data) == response['bytes']
            if 'gzipBytesDecoded' in response:
                assert 0 < len(data) <= 16 * 1024 * 1024
                data = gzip.decompress(data)
                assert len(data) == response['gzipBytesDecoded']
            response['body'] = json.loads(data)
        finally:
            command('http.body', dict(id=handle, release=True))
    assert response['status'] < 400, response
    return response
