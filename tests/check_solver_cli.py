# SPDX-License-Identifier: GPL-3.0-or-later
"""Bounded offline CLI checks; never contacts a node or network service."""
import json
import subprocess
import sys

cli = sys.argv[1]
checks = 0

def run(*args):
    return subprocess.run([cli, *args], capture_output=True, text=True, timeout=10)

def check(ok, message):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(message)

for args in [(), ('--help',)]:
    r = run(*args)
    check(r.returncode == 0 and 'OFFLINE' in r.stdout and 'graphs_completed' not in r.stdout, 'launch executed work')
for args in [('--graphs', '1'), ('--run', '--edge-bits', '29'), ('--run', '--edge-bits', '5'),
             ('--run', '--graphs', '65'), ('--run', '--graphs', '5', '--edge-bits', '14'),
             ('--run', '--nonce', '4294967295', '--graphs', '2'), ('--run', '--memory-bytes', '8388609'),
             ('--run', '--work-steps', '1000001'), ('--run', '--max-solutions', '65'), ('--run', '--run'),
             ('--run', '--seed', '-1'), ('--run', '--pool', 'localhost')]:
    check(run(*args).returncode == 2, f'unsafe/bad CLI accepted {args}')
r = run('--run', '--seed', '0', '--graphs', '1')
check(r.returncode == 0, 'small synthetic run failed')
j = json.loads(r.stdout)
check(j['synthetic'] is True and j['mainnet_validation'] is False and j['edge_bits'] == 10, 'misleading proof label')
check(j['graphs_completed'] == 1 and j['edges_generated'] == 1024 and j['status'] == 'complete', 'wrong graph counters')
check(j['elapsed_seconds'] > 0 and j['graphs_per_second'] > 0 and j['workspace_peak_bytes'] < 1024*1024, 'metrics unavailable')
r = run('--run', '--work-steps', '10')
j = json.loads(r.stdout)
check(r.returncode == 3 and j['graphs_completed'] == 0 and j['graphs_per_second'] == 0 and j['status'] == 'work_limit', 'partial run inflated throughput')
r = run('--run', '--memory-bytes', '1')
j = json.loads(r.stdout)
check(r.returncode == 3 and j['graphs_started'] == 0 and j['status'] == 'memory_limit', 'memory preflight ignored')
print(f'PASS: {checks} offline solver CLI assertions; reduced graphs only')
