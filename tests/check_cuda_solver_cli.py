# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Miner contributors
"""CPU-only CLI, planning and fail-closed execution. No CUDA driver is used."""
import json
import subprocess
import sys
checks = 0

def run(args, status):
    global checks
    result = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=3)
    assert result.returncode == status, (args, result.returncode, result.stderr)
    checks += 1
    return result

for args in [[], ['--help']]:
    assert 'Usage:' in run(args, 0).stdout
small = json.loads(run(['--plan'], 0).stdout)
big = json.loads(run(['--plan', '--edge-bits', '29'], 0).stdout)
assert small['total_payload_bound_bytes'] < 8*1024*1024
assert 6*1024**3 < big['total_payload_bound_bytes'] < 8*1024**3
checks += 2
v2 = json.loads(run(['--plan', '--v2', '--edge-bits', '29'], 0).stdout)
assert v2['total_payload_bound_bytes'] < 8*1024**3
checks += 1
# The pipelined tail adds host-side storage only: the device plan is unchanged.
base = json.loads(run(['--plan', '--edge-bits', '29', '--v2'], 0).stdout)
pipe = json.loads(run(['--plan', '--edge-bits', '29', '--v2', '--pipelined-tail'], 0).stdout)
assert base == pipe and pipe['device_payload_bytes'] == 8060141576
checks += 2
run(['--plan', '--pipelined-tail', '--pipelined-tail'], 2)
for flag in ['--bucketed', '--endpoint-locality', '--fused-rebucket', '--v2']:
    run(['--plan', '--v2', flag], 2)
assert 'not-built:'  in run(['--run'], 1).stderr
r = json.loads(run(['--run', '--memory-bytes', '1'], 3).stdout)
assert r['status'] == 'memory_limit' and r['graphs_started'] == 0 and not r['candidates']
checks += 1
r = json.loads(run(['--run', '--allow-full-size', '--edge-bits', '29'], 3).stdout)
assert r['status'] == 'memory_limit' and r['graphs_started'] == 0
checks += 1
r = json.loads(run(['--run', '--work-steps', '1'], 3).stdout)
assert r['status'] == 'work_limit' and r['graphs_started'] == 0
checks += 1
for args in [
    ['--run', '--edge-bits', '29'], ['--run', '--edge-bits', '20'], ['--run', '--run'],
    ['--plan', '--graphs', '0'], ['--plan', '--graphs', '129'],
    ['--plan', '--graphs', '2', '--nonce', '4294967295'],
    ['--plan', '--run'], ['--seed', '1'], ['--plan', '--nonce', '4294967296'],
    ['--plan', '--memory-bytes', '-1'], ['--run', '--timeout-ms', '0'],
    ['--run', '--timeout-ms', '600001'], ['--run', '--trim-rounds', '0'],
    ['--plan', '--survivors', '1048577'], ['--plan', '--work-steps', '18446744073709551616'],
    ['--plan', '--max-solutions', '0'], ['--public-pool', 'example.invalid'],
]:
    run(args, 2)
print(f'{checks} CUDA offline CLI assertions passed; disabled adapter only')
