# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Miner contributors
"""Disabled adapter behavior only: never initializes a real GPU or loads CUDA."""
import subprocess
import sys

checks = 0
for args in [[], ['--help']]:
    result = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=3)
    assert result.returncode == 0 and 'Usage:' in result.stdout
    checks += 1
for args in [['--list'], ['--list', '--memory']]:
    result = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=3)
    assert result.returncode == 1 and 'not-built:' in result.stderr
    checks += 1
for args in [['--memory'], ['--mine'], ['--list', '--allocate'], ['--help', '--list']]:
    result = subprocess.run([sys.argv[1], *args], capture_output=True, text=True, timeout=3)
    assert result.returncode == 2 and 'Invalid arguments' in result.stderr
    checks += 1
print(f'{checks} disabled CUDA CLI assertions passed')
