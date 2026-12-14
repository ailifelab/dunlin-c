"""Visible, expiring test disposition; never a product acceptance pass."""
import argparse
import datetime
import json
from pathlib import Path


def quarantined_tests(path=None, *, manifest=None, today=None):
    source = Path(manifest) if manifest else Path(__file__).with_suffix('.json')
    rows = json.loads(source.read_text())['tests']
    result = []
    for row in rows:
        assert all(isinstance(row.get(key), str) and row[key].strip()
                   for key in ('path', 'owner', 'expires', 'reason', 'tracking')), row
        expiry = datetime.date.fromisoformat(row['expires'])
        if path is None or row['path'] == path:
            if (today or datetime.date.today()) > expiry:
                raise RuntimeError('quarantine expired: {} ({})'.format(row['path'], row['expires']))
            result.append(row)
    if path is not None and not result:
        raise RuntimeError('missing quarantine disposition: ' + path)
    return result


def announce_quarantine(path=None):
    rows = quarantined_tests(path)
    print('quarantined tests (excluded integration remains unverified):', flush=True)
    for row in rows:
        print('quarantined: {path}; owner={owner}; expires={expires}; tracking={tracking}; reason={reason}'.format(**row), flush=True)
    return rows


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--list', action='store_true')
    parser.parse_args()
    announce_quarantine()
