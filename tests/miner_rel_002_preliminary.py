#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bounded, offline reference-host paired qualification. Run under an exclusive lease.

Uses the same synthetic C29S graph population, stock-as-found GPU profile,
workers, and duration limits for both executable identities. No pool/login,
clock/voltage changes, or production configuration. Raw output stays private.
"""
import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import time

try:
    import psutil
except ImportError:
    psutil = None


def sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def sample():
    fields = 'temperature.gpu,power.draw,power.limit,utilization.gpu,memory.used,clocks.gr,clocks.mem'
    result = subprocess.run(['nvidia-smi', '--query-gpu=' + fields, '--format=csv,noheader,nounits'],
                            check=True, capture_output=True, text=True, timeout=8)
    values = next(csv.reader(result.stdout.splitlines()))
    return dict(zip(fields.split(','), [float(v.strip()) for v in values]))


def parse(path):
    result = {'graphs': {}, 'proofs': [], 'digests': {}, 'retries': [], 'complete_gps': None,
              'steady_gps': None, 'steady_graphs': None, 'steady_seconds': None, 'summary': None}
    for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
        parts = line.split()
        if not parts:
            continue
        if parts[0] == 'graph' and len(parts) >= 10:
            nonce, fault, survivors, proofs = map(int, parts[1:5])
            if str(nonce) in result['graphs']:
                raise RuntimeError('duplicate graph completion')
            result['graphs'][str(nonce)] = [fault, survivors, proofs]
        elif parts[0] == 'proof' and len(parts) == 34:
            result['proofs'].append([int(v) for v in parts[1:]])
        elif parts[0] == 'survivor-digest' and len(parts) == 5:
            result['digests'][parts[1]] = parts[2:]
        elif parts[0] == 'retry':
            result['retries'].append(parts[1:])
        elif parts[0] == 'steady' and len(parts) >= 4:
            result['steady_graphs'] = int(parts[1])
            result['steady_seconds'] = float(parts[2])
            result['steady_gps'] = float(parts[3])
        else:
            m = re.match(r'^(\d+) graphs, (\d+) proofs, (\d+) fallbacks, ([0-9.]+) seconds, ([0-9.]+) graphs/s', line)
            if m:
                result['summary'] = {'graphs': int(m.group(1)), 'proofs': int(m.group(2)),
                                     'fallbacks': int(m.group(3)), 'seconds': float(m.group(4)),
                                     'gps': float(m.group(5))}
                result['complete_gps'] = float(m.group(5))
    result['proofs'].sort()
    return result


def run_arm(exe, label, layout, out, trace, end):
    if time.monotonic() + 185 > end:
        raise RuntimeError('qualification time budget exhausted')
    env = os.environ.copy()
    for key in ('X10_SURVIVOR_DIGEST', 'X10_FORCE_PADDING', 'X10_SEARCH_CAP', 'X10_SEARCH_CAP_GRAPHS', 'X10_K_SEARCH_CAP', 'X10_K_DUMP_DIR', 'X10_PADDING_TRACE'):
        env.pop(key, None)
    if trace:
        env['X10_SURVIVOR_DIGEST'] = '1'
    chunks = ((0, 128), (128, 96))
    total_graphs = sum(count for _, count in chunks)
    samples = []
    start = time.monotonic()
    merged = {'graphs': {}, 'proofs': [], 'digests': {}, 'retries': [], 'steady_graphs': 0,
              'steady_seconds': 0.0, 'summary_seconds': 0.0, 'summary_proofs': 0, 'summary_fallbacks': 0}
    exit_code = 0
    for index, (first, count) in enumerate(chunks, 1):
        if time.monotonic() + 185 > end:
            raise RuntimeError('qualification time budget exhausted')
        log = out / (label + f'-b{index}.log')
        cmd = [str(exe), str(first), str(count), '--cpu-workers', '3', '--timeout-ms', '180000']
        if layout == '8g':
            cmd += ['--mem-mode', '8g']
        chunk_start = time.monotonic()
        with log.open('wb') as stream:
            p = subprocess.Popen(cmd, cwd=out, env=env, stdout=stream, stderr=subprocess.STDOUT)
            try:
                while p.poll() is None:
                    current = sample()
                    current['elapsed_s'] = time.monotonic() - start
                    if psutil is not None:
                        try:
                            proc = psutil.Process(p.pid)
                            current['rss_bytes'] = proc.memory_info().rss
                            current['handles'] = proc.num_handles() if hasattr(proc, 'num_handles') else None
                            current['threads'] = proc.num_threads()
                        except (OSError, psutil.Error):
                            pass
                    samples.append(current)
                    if current['temperature.gpu'] >= 80:
                        raise RuntimeError('thermal safety limit reached')
                    if time.monotonic() - chunk_start >= 185 or time.monotonic() >= end:
                        raise RuntimeError('arm timeout')
                    try:
                        p.wait(timeout=1.0)
                    except subprocess.TimeoutExpired:
                        pass
            finally:
                if p.poll() is None:
                    p.terminate()
                    try:
                        p.wait(timeout=8)
                    except subprocess.TimeoutExpired:
                        p.kill()
                        p.wait(timeout=8)
        chunk = parse(log)
        if p.returncode != 0:
            exit_code = p.returncode
        merged['graphs'].update(chunk['graphs'])
        merged['proofs'].extend(chunk['proofs'])
        merged['digests'].update(chunk['digests'])
        merged['retries'].extend(chunk['retries'])
        if chunk['summary']:
            merged['summary_seconds'] += chunk['summary']['seconds']
            merged['summary_proofs'] += chunk['summary']['proofs']
            merged['summary_fallbacks'] += chunk['summary']['fallbacks']
        if chunk['steady_graphs'] is not None and chunk['steady_seconds'] is not None:
            merged['steady_graphs'] += chunk['steady_graphs']
            merged['steady_seconds'] += chunk['steady_seconds']
    merged['proofs'].sort()
    (out / (label + '.telemetry.json')).write_text(json.dumps(samples, indent=2))
    data = {
        'graphs': merged['graphs'], 'proofs': merged['proofs'], 'digests': merged['digests'],
        'retries': merged['retries'],
        'complete_gps': total_graphs / merged['summary_seconds'] if merged['summary_seconds'] > 0 else None,
        'steady_gps': merged['steady_graphs'] / merged['steady_seconds'] if merged['steady_seconds'] > 0 else None,
        'exit_code': exit_code, 'wall_seconds': time.monotonic() - start,
        'max_vram_mib': max((v['memory.used'] for v in samples), default=None),
        'max_temp_c': max((v['temperature.gpu'] for v in samples), default=None),
        'max_rss_bytes': max((v['rss_bytes'] for v in samples if 'rss_bytes' in v), default=None),
        'max_handles': max((v['handles'] for v in samples if v.get('handles') is not None), default=None),
    }
    (out / (label + '.json')).write_text(json.dumps(data, indent=2))
    if exit_code != 0 or len(data['graphs']) != total_graphs or data['retries'] or any(v[0] for v in data['graphs'].values()):
        raise RuntimeError(label + ' solver failure or incomplete graph population; preserve evidence')
    if trace and len(data['digests']) != total_graphs:
        raise RuntimeError(label + ' incomplete survivor digests')
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--candidate', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--budget-seconds', type=int, default=1200, choices=range(600, 3601))
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=False)
    end = time.monotonic() + args.budget_seconds
    summary = {'pre_gpu': sample(), 'layouts': {}}
    try:
        for layout in ('12g', '8g'):
            exes = {k: path / ('tst-miner-' + layout + '.exe') for k, path in
                    [('baseline', args.baseline), ('candidate', args.candidate)]}
            identities = {k: sha(v) for k, v in exes.items()}
            runs = []
            for session, order in enumerate((('baseline', 'candidate'), ('candidate', 'baseline')), 1):
                for arm in order:
                    label = f'{layout}-session{session}-{arm}'
                    print('running', label, flush=True)
                    data = run_arm(exes[arm], label, layout, args.out, False, end)
                    runs.append({'label': label, 'arm': arm, **{k: data[k] for k in
                        ('complete_gps', 'steady_gps', 'wall_seconds', 'max_vram_mib', 'max_temp_c', 'max_rss_bytes', 'max_handles')}})
            traces = {}
            for arm in ('baseline', 'candidate'):
                print('parity', layout, arm, flush=True)
                traces[arm] = run_arm(exes[arm], f'{layout}-parity-{arm}', layout, args.out, True, end)
            parity = all(traces['baseline'][k] == traces['candidate'][k] for k in ('graphs', 'proofs', 'digests'))
            summary['layouts'][layout] = {'sha256': identities, 'runs': runs, 'parity': parity,
                'proof_count': len(traces['candidate']['proofs']),
                'median_complete_gps': {arm: statistics.median(r['complete_gps'] for r in runs if r['arm'] == arm)
                                       for arm in exes},
                'median_steady_gps': {arm: statistics.median(r['steady_gps'] for r in runs if r['arm'] == arm)
                                     for arm in exes}}
            if not parity:
                raise RuntimeError(layout + ' survivor/proof parity mismatch')
    finally:
        summary['post_gpu'] = sample()
        (args.out / 'summary.json').write_text(json.dumps(summary, indent=2))
        files = sorted(args.out.iterdir())
        (args.out / 'SHA256SUMS').write_text(''.join(f'{sha(p)}  {p.name}\n' for p in files if p.is_file()))
    print(json.dumps(summary, indent=2))


if __name__ == '__main__':
    main()
