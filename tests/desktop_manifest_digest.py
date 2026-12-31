"""Independent byte-level oracle for the two existing file manifest formats."""
from hashlib import sha256
import json


def file_manifest(root):
    rows = []
    for path in root.rglob('*'):
        if path.is_file():
            data = path.read_bytes()
            rows.append(dict(path=path.relative_to(root).as_posix(), digest=sha256(data).hexdigest(), size=len(data)))
    rows.sort(key=lambda item: item['path'].encode())
    wire = json.dumps(rows, ensure_ascii=False, separators=(',', ':')).replace('/', '\\/')
    return rows, sha256(wire.encode()).hexdigest()
