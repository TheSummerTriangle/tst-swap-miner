# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Miner contributors
"""Independent integer/hash models and CLI failure semantics. No network or mining."""
import hashlib
from pathlib import Path
import random
import subprocess
import sys

cli, driver, *mainnet_fixtures = sys.argv[1:]
checks = 0

def run(program, *args):
    return subprocess.run([program, *args], text=True, capture_output=True, timeout=5)

def check(condition, message):
    global checks
    checks += 1
    if not condition:
        raise AssertionError(message)

# Python's BLAKE2 implementation is independent of the shared C reference hash.
for size in [0, 1, 3, 127, 128, 129, 255, 256, 4096]:
    data = bytes(i % 256 for i in range(size))
    result = run(driver, '--hash', data.hex())
    check(result.returncode == 0 and result.stdout.strip() == hashlib.blake2b(data, digest_size=32).hexdigest(),
          f'BLAKE2b-256 boundary length {size}')

# Official FORCE_FULL_128_BITS path is exact H*D <= 2**256-1.
# The 64-bit path additionally rejects the invalid-proof all-ones hash.
# Positive difficulties only: the API deliberately rejects zero.
maximum = (1 << 256) - 1
rng = random.Random(0xC29)
cases = []
for d in [1, 2, 3, 1 << 32, (1 << 64) - 1, 1 << 64, (1 << 64) + 1, (1 << 127), (1 << 128) - 1]:
    boundary = maximum // d
    for h in [0, 1, boundary - 1, boundary, min(boundary + 1, maximum), maximum]:
        cases.append((h, d))
for _ in range(128):
    d = rng.randrange(1, 1 << rng.choice([8, 32, 64, 96, 128]))
    h = rng.getrandbits(rng.choice([64, 128, 192, 256]))
    cases.append((h, d))
for h, d in cases:
    result = run(driver, '--difficulty', h.to_bytes(32, 'big').hex(), str(d))
    expected = h * d <= maximum and not (d < 1 << 64 and h == maximum)
    check(result.returncode == 0 and result.stdout.strip() == str(int(expected)), f'target mismatch H={h} D={d}')

base = ['--pre-pow', '0b0b', '--nonce', '16909060', '--proof', ','.join(map(str, range(32)))]
r = run(cli, '--help')
check(r.returncode == 0 and 'Offline' in r.stdout, 'CLI help')
r = run(cli, *base)
check(r.returncode == 1 and 'endpoints do not match' in r.stdout, 'invalid cycle CLI')
for args in [[], ['--bad'], base + ['--nonce', '1'],
             ['--pre-pow', '0g', '--nonce', '0', '--proof', ''],
             ['--pre-pow', '', '--nonce', '4294967296', '--proof', ''],
             base + ['--difficulty', '0'], base + ['--difficulty', str(1 << 128)],
             ['--pre-pow', '00' * 252, '--nonce', '0', '--proof', ''],
             ['--pre-pow', '', '--nonce', '-1', '--proof', '0']]:
    check(run(cli, *args).returncode == 2, f'malformed CLI accepted: {args[:2]}')
for size in [0, 31]:
    r = run(cli, '--pre-pow', '', '--nonce', '0', '--proof', ','.join(map(str, range(size))))
    check(r.returncode == 1 and '32 edges' in r.stdout, 'wrong proof length CLI')
for fixture in mainnet_fixtures:
    pre_pow, nonce, proof, difficulty, node_hash, *_ = Path(fixture).read_text().splitlines()
    args = ['--pre-pow', pre_pow, '--nonce', nonce, '--proof', proof, '--difficulty', difficulty]
    result = run(cli, *args)
    digest = bytes.fromhex(node_hash)[::-1].hex()
    check(result.returncode == 0 and digest in result.stdout, f'mainnet CLI verification {fixture}')
    args[3] = str(int(nonce) ^ 1)
    check(run(cli, *args).returncode == 1, f'mutated mainnet nonce accepted {fixture}')
print(f'PASS: {checks} independent hash/arithmetic and CLI assertions')
