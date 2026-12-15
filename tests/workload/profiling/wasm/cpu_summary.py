#!/usr/bin/env python3
"""Rank V8 self samples per isolate. This is diagnostic, not native perf."""
import argparse
from collections import Counter
import json
from pathlib import Path

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('paths', nargs='+', type=Path)
    parser.add_argument('--top', type=int, default=12)
    opts = parser.parse_args()
    for path in opts.paths:
        profile = json.loads(path.read_text())
        nodes = {n['id']:n['callFrame'] for n in profile['nodes']}
        counts = Counter()
        for id_ in profile.get('samples', []):
            f = nodes[id_]
            counts[f['functionName'], f.get('url',''), f.get('lineNumber',-1)+1] += 1
        total = counts.total()
        print(f'{path.name}: {total} samples')
        for (fn,url,line), n in counts.most_common(opts.top):
            print(f'  {n:6}  {100*n/total:6.2f}%  {fn or "<anonymous>"} {url}:{line}')
    return 0
if __name__ == '__main__':
    raise SystemExit(main())
