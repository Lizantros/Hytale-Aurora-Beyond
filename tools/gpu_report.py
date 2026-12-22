"""Summarize the last complete Aurora capture in each log."""
import math
import re
import statistics
import sys
from collections import defaultdict
from pathlib import Path


def capture(lines):
    complete = None
    rows = defaultdict(list)
    expected = 0
    for line in lines:
        if m := re.search(r'PROFILE begin (\d+)', line):
            rows = defaultdict(list)
            expected = int(m[1])
        elif 'PROFILE aborted' in line:
            expected = 0
        elif not expected:
            continue
        elif m := re.search(r'PROFILE terrain draws=(\d+) submitted=(\d+)', line):
            rows['Terrain draws'].append(int(m[1]))
            rows['Terrain submissions'].append(int(m[2]))
        elif m := re.search(r'PROFILE frame GPU ([\d.]+) ms', line):
            rows['Frame'].append(float(m[1]))
        elif m := re.search(r'PROFILE\s+([\d.]+) ms\s+\d+x\s+(.+)', line):
            rows[m[2].strip()].append(float(m[1]))
        elif 'PROFILE complete' in line:
            if len(rows['Frame']) == expected:
                complete = rows
            expected = 0
    if not complete:
        raise ValueError('No complete capture')
    return complete


if __name__ == '__main__':
    if not sys.argv[1:]:
        sys.exit('Usage: python3 tools/gpu_report.py baseline.log [candidate.log ...]')
    for path in sys.argv[1:]:
        with Path(path).open(errors='replace') as log:
            data = capture(log)
        if 'Terrain draws' in data:
            draws = statistics.median(data.pop('Terrain draws'))
            elements = statistics.median(data.pop('Terrain submissions'))
            print(f'{path}: median {draws:g} terrain draws, {elements:g} submitted vertices/indices')
        print(path, '   median ms   p95 ms   samples   pass')
        for name, values in sorted(data.items(), key=lambda item: -sum(item[1])):
            p95 = sorted(values)[math.ceil(len(values)*.95)-1]
            print(f'{statistics.median(values):12.3f} {p95:9.3f} {len(values):9}   {name}')
