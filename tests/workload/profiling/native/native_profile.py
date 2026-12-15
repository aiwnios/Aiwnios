#!/usr/bin/env python3
"""Attribute Linux perf samples to host and guest JIT functions by sampled PC."""
import argparse
import bisect
from collections import Counter, defaultdict
from dataclasses import dataclass
import json
from pathlib import Path
import re
import subprocess
import sys

HEADER = re.compile(r'^\s*(\d+)\s+(\S+):\s*$')
FRAME = re.compile(r'^\s*((?:0x)?[0-9a-fA-F]+)\s+(.*?)\s+\((.*)\)\s*$')


@dataclass(frozen=True)
class Frame:
    pc: int
    sym: str
    dso: str


class GuestMap:
    def __init__(self, path=None):
        ranges = set()
        self.rejected = 0
        if path:
            for line in Path(path).read_text(errors='replace').splitlines():
                try:
                    entry, lo, hi, name = line.split(maxsplit=3)
                    entry, lo, hi = (int(x, 16) for x in (entry, lo, hi))
                    if not 0 < lo < hi or not name.strip():
                        raise ValueError
                    ranges.add((lo, hi, entry, name))
                except ValueError:
                    self.rejected += 1
        self.ranges = len(ranges)
        # Disjoint segments avoid silently losing an outer range after a nested
        # range ends. Resolve conflicting candidates deterministically.
        events = defaultdict(lambda: ([], []))
        for lo, hi, entry, name in ranges:
            key = (hi - lo, entry != lo, lo, hi, entry, name)
            events[lo][0].append(key)
            events[hi][1].append(key)
        self.starts, self.candidates, active = [], [], set()
        for pc, (add, remove) in sorted(events.items()):
            active.difference_update(remove)
            for key in add:
                active.add(key)
            candidates = tuple(sorted(active))
            if not self.candidates or candidates != self.candidates[-1]:
                self.starts.append(pc)
                self.candidates.append(candidates)

    def label(self, frame):
        pos = bisect.bisect_right(self.starts, frame.pc) - 1
        if pos >= 0 and self.candidates[pos]:
            candidates = self.candidates[pos]
            names = tuple(sorted({key[-1] for key in candidates}))
            offset = frame.pc - candidates[0][2] if len(candidates) == 1 else None
            return ('guest:' + names[0] if len(names) == 1
                    else 'guest:[ambiguous]'), names, offset
        return f'host:{frame.sym} [{frame.dso}]', (), None


def samples(lines, diagnostics):
    metric = None
    frames = []
    for line in lines:
        if header := HEADER.fullmatch(line):
            if metric is not None:
                yield metric, period, frames
            period, metric = int(header[1]), header[2]
            frames = []
        elif not line.strip():
            if metric is not None:
                yield metric, period, frames
                metric = None
        elif metric is not None:
            frame = FRAME.fullmatch(line)
            if frame:
                frames.append(Frame(int(frame[1], 16), frame[2], frame[3]))
            else:
                diagnostics['unparsed_frames'] += 1
        else:
            diagnostics['unexpected_lines'] += 1
    if metric is not None:
        yield metric, period, frames


def summarize(lines, guest, top):
    diagnostics = Counter()
    stats = defaultdict(lambda: dict(samples=0, period=0, missing_pc=0,
                                     guest_period=0, unresolved_self_period=0,
                                     ambiguous_guest_period=0,
                                     self=Counter(), inclusive=Counter(),
                                     pc=Counter(), guest_offset=Counter(), stacks=Counter()))
    for metric, weight, frames in samples(lines, diagnostics):
        data = stats[metric]
        data['samples'] += 1
        data['period'] += weight
        if not frames:
            data['missing_pc'] += 1
            data['unresolved_self_period'] += weight
            continue
        labels = [guest.label(x) for x in frames]
        # Perf can print inline host frames with the same PC. The first is the
        # innermost and owns self. Inclusive is counted once per label per sample.
        leaf, names, offset = labels[0]
        if len(names) > 1:
            data['ambiguous_guest_period'] += weight
            data['unresolved_self_period'] += weight
        elif names:
            data['guest_period'] += weight
        elif frames[0].sym == '[unknown]':
            data['unresolved_self_period'] += weight
        data['self'][leaf] += weight
        data['inclusive'].update({label: weight for label, _, _ in labels})
        data['pc'][(leaf, f'0x{frames[0].pc:x}')] += weight
        if offset is not None:
            data['guest_offset'][(leaf, f'+0x{offset:x}')] += weight
        data['stacks'][tuple(label for label, _, _ in labels)] += weight
    for data in stats.values():
        for key in ('self', 'inclusive', 'pc', 'guest_offset', 'stacks'):
            count = data[key]
            data[key] = [
                dict(key=name, period=value, share=round(value / data['period'], 7)
                     if data['period'] else 0)
                for name, value in sorted(count.items(), key=lambda x: (-x[1], x[0]))[:top]
            ]
    return dict(schema=1, map_ranges=guest.ranges, invalid_map_rows=guest.rejected,
                diagnostics=dict(diagnostics), events=dict(stats))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument('--perf-data', type=Path)
    source.add_argument('--script', type=Path, help='saved perf-script output')
    parser.add_argument('--guest-map', type=Path)
    parser.add_argument('--top', type=int, default=30)
    args = parser.parse_args()
    guest = GuestMap(args.guest_map)
    if args.top < 1:
        parser.error('--top must be positive')
    if args.script:
        with args.script.open(errors='replace') as lines:
            report = summarize(lines, guest, args.top)
    else:
        cmd = ['perf', 'script', '-i', str(args.perf_data),
               '-F', 'event,ip,sym,dso,period']
        with subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True, errors='replace') as p:
            report = summarize(p.stdout, guest, args.top)
            if p.wait():
                sys.exit('perf script failed')
    if not report['events']:
        sys.exit('no samples parsed; check the recording and perf script format')
    json.dump(report, sys.stdout, indent=2)
    print()


if __name__ == '__main__':
    main()
