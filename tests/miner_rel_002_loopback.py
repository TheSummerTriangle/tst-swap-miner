#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run a bounded packaged miner against the existing local B34 fixture pool.

Explicit isolated config, loopback only, no production pool or wallet. The
fixture deliberately drops the first connection and pushes fresh jobs. Use
under the reference-host exclusive lease, never against a live pool.
"""
import argparse
import json
import os
from pathlib import Path
import select
import socket
import subprocess
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from miner_rel_002_preliminary import sample


class FirstConnectionDropProxy:
    """Drop after a complete, acknowledged share on the authenticated first connection."""
    def __init__(self, target_port, enable_drop=True):
        self.target_port = target_port
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(8)
        self.listener.settimeout(0.1)
        self.port = self.listener.getsockname()[1]
        self.stop = threading.Event()
        self.first = enable_drop
        self.accepted = 0
        self.drop_confirmed = False
        self.lock = threading.Lock()
        threading.Thread(target=self._serve, daemon=True).start()

    def _pipe(self, client, upstream, drop):
        pending = {}
        buffers = {client: b'', upstream: b''}
        logged_in = False
        acknowledged_share = False
        try:
            while not self.stop.is_set():
                ready, _, _ = select.select([client, upstream], [], [], 0.5)
                for source in ready:
                    data = source.recv(65536)
                    if not data:
                        return
                    buffers[source] += data
                    if len(buffers[source]) > 1024 * 1024:
                        raise ValueError('fixture proxy frame too large')
                    while b'\n' in buffers[source]:
                        frame, buffers[source] = buffers[source].split(b'\n', 1)
                        message = json.loads(frame)
                        rid = message.get('id')
                        if source is client:
                            if rid is not None:
                                pending[rid] = message.get('method')
                            upstream.sendall(frame + b'\n')
                        else:
                            method = pending.pop(rid, None)
                            if method == 'login' and message.get('result') == 'ok':
                                logged_in = True
                            elif method == 'submit' and logged_in and message.get('result') == 'ok':
                                acknowledged_share = True
                            client.sendall(frame + b'\n')
                            if drop and acknowledged_share and not pending and not buffers[client]:
                                self.drop_confirmed = True
                                return
        except (OSError, ValueError):
            pass
        finally:
            for sock in (client, upstream):
                try:
                    sock.close()
                except OSError:
                    pass

    def _serve(self):
        while not self.stop.is_set():
            try:
                client, _ = self.listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with self.lock:
                self.accepted += 1
                drop = self.first
                self.first = False
            try:
                upstream = socket.create_connection(('127.0.0.1', self.target_port), timeout=5)
            except OSError:
                client.close()
                continue
            threading.Thread(target=self._pipe, args=(client, upstream, drop), daemon=True).start()

    def close(self):
        self.stop.set()
        try:
            self.listener.close()
        except OSError:
            pass


def validate_session(session, snapshot, returncode, duration, wall_seconds, proxy_connections, drop_confirmed, expected_fallbacks=0, guardian=None):
    """Reject incomplete or inconsistent runs before writing a passing summary."""
    if guardian is None or guardian.get('reason') != 'duration_limit' or guardian.get('restarts') != 0 or guardian.get('hangs') != 0:
        raise RuntimeError('watchdog/Guardian terminal outcome incomplete')
    if returncode != 0 or session.get('reason') != 'duration_limit':
        raise RuntimeError('loopback did not terminate at its requested duration')
    # Guardian's launch/stop overhead is included in its wall deadline, so a
    # worker may have slightly less than the configured interval to mine.
    if not duration - 2 <= session.get('elapsed_seconds', -1) <= duration + 2 or wall_seconds < duration - 2:
        raise RuntimeError('loopback runtime incomplete')
    if not drop_confirmed or proxy_connections != 2 or snapshot.get('connections') != 2 or session.get('connections') != 2 or session.get('reconnects') != 1:
        raise RuntimeError('expected one post-acknowledgement reconnect')
    if 'failure' not in snapshot or snapshot['failure'] is not None or len(snapshot.get('jobs', {})) < 3 or session.get('replacements', 0) < 2:
        raise RuntimeError('fixture failure or incomplete job replacements')
    submits = snapshot.get('submits', [])
    if not submits or session.get('submissions') != len(submits) or session.get('accepted') != len(submits):
        raise RuntimeError('fixture and miner share accounting mismatch')
    ids = [(s['pre_pow'], s['nonce'], tuple(s['pow'])) for s in submits]
    if len(ids) != len(set(ids)) or any(s['pre_pow'] is None or s['outcome'] != 'ok' for s in submits):
        raise RuntimeError('duplicate/unknown/rejected fixture share')
    if {s['connection'] for s in submits} != {1, 2}:
        raise RuntimeError('no acknowledged work before and after disconnect')
    for counter in ('rejected', 'remote_stale', 'lost_submissions', 'timeouts', 'protocol_errors', 'authentication_failures', 'share_queue_full'):
        if session.get(counter) != 0:
            raise RuntimeError(f'unexpected or missing counter: {counter}')
    if session.get('solver_retries') != expected_fallbacks or session.get('solver_fallbacks') != expected_fallbacks:
        raise RuntimeError('unexpected solver recovery count')
    if session.get('solver_fault_mask') != (32 if expected_fallbacks else 0):
        raise RuntimeError('unexpected solver fault mask')
    return submits


# Recovery policy compiled into the miner: eight consecutive graph faults end one
# worker (include/tst/productive_health.hpp), and the supervisor replaces that
# worker at most twice (include/tst/supervisor.hpp).
FAULTS_PER_WORKER = 8
SOLVER_RECOVERIES = 2
# The supervisor returns as soon as recovery is exhausted. The budget only has to
# outlast three workers and their cooldowns, so a slow host is not misreported.
EXHAUSTION_DURATION_S = 600


def parse_events(stderr_text):
    """Return the Guardian exit record and solver health records from miner stderr."""
    guardian, health = {}, []
    for line in stderr_text.splitlines():
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if not isinstance(event, dict):
            continue
        if event.get('event') == 'guardian' and event.get('action') == 'exit':
            guardian = event
        if event.get('event') == 'solver_health':
            health.append(event)
    return guardian, health


def validate_exhaustion(returncode, guardian, health, failure=None):
    """Require two bounded solver recoveries followed by a terminal stop."""
    workers = SOLVER_RECOVERIES + 1
    faults = workers * FAULTS_PER_WORKER
    expected = {'reason': 'solver_recovery_failed', 'solver_recoveries': SOLVER_RECOVERIES,
                'restarts': SOLVER_RECOVERIES, 'hangs': 0, 'solver_retries': faults,
                'solver_fallbacks': faults, 'solver_fault_mask': 32}
    observed = {key: guardian.get(key) for key in expected}
    exhausted = sum(e.get('action') == 'recovery_required' and
                    e.get('reason') == 'solver_recovery_exhausted' for e in health)
    if returncode != 7 or observed != expected or exhausted != workers or failure is not None:
        raise RuntimeError('packaged recovery exhaustion/terminal diagnostics mismatch: '
                           f'exit={returncode} guardian={observed} exhausted_workers={exhausted}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--exe', type=Path, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--duration', type=int, default=75, choices=range(30, 1801))
    parser.add_argument('--memory-layout', default='auto', choices=('auto', '12g', '8g'))
    parser.add_argument('--expected-fallbacks', type=int, choices=range(0, 9), default=0)
    parser.add_argument('--expect-exhaustion', action='store_true')
    args = parser.parse_args()
    if args.expect_exhaustion:
        args.duration = max(args.duration, EXHAUSTION_DURATION_S)
    args.out.mkdir(parents=True, exist_ok=False)
    # Reuse the existing private loopback qualification fixture, with all
    # mutable paths specified explicitly instead of its historic defaults.
    sys.path.insert(0, str(args.source / 'docs/receipts/2026-12-17-b34-01-windows/harness'))
    from b34w_common import FixturePool
    fixture = args.source / 'tests/fixtures/swap-mainnet-16276124.txt'
    pool = FixturePool(fixture, job_interval=3600 if args.expect_exhaustion else 5, drop_first_after_login=False,
                       job_prefix='rel002-', event_path=args.out / 'pool-events.jsonl')
    proxy = FirstConnectionDropProxy(pool.port, enable_drop=not args.expect_exhaustion)
    pci = subprocess.check_output(['nvidia-smi', '--query-gpu=pci.bus_id', '--format=csv,noheader'], text=True).strip()
    config = {
        'schema_version': 1, 'default_profile': 'default',
        'defaults': {
            'pool': {'endpoints': [f'127.0.0.1:{proxy.port}'], 'login': 'rel002-fixture', 'password': 'x'},
            'session': {'coin': 'xwp', 'duration_ms': args.duration*1000, 'max_reconnects': 2,
                        'connect_timeout_ms': 3000, 'response_timeout_ms': 2000},
            'worker': {'cpu_workers': 3}, 'watchdog': {'enabled': True, 'timeout_ms': 30000, 'max_restarts': 5},
            'guardian': {'directory': str(args.out / 'guardian'), 'pci': pci, 'core_c': 80, 'hysteresis': 5,
                         'hotspot_c': 0, 'memory_c': 0, 'minimum_gps': 0},
            'statistics': {'persist': False, 'history_enabled': False}, 'node': {'enabled': False},
            'console': {'output': 'json', 'color': 'never', 'unicode': 'never', 'report_interval_ms': 1000},
            'device': {'index': 0, 'memory_layout': args.memory_layout}, 'multi_gpu': {'enabled': False}, 'engine': {'id': 'sch1', 'fallback': False}
        }, 'profiles': {}
    }
    config_path = args.out / 'fixture-config.json'
    config_path.write_text(json.dumps(config), encoding='utf-8')
    env = os.environ.copy()
    for key in ('X10_SEARCH_CAP', 'X10_SEARCH_CAP_GRAPHS', 'X10_FORCE_PADDING', 'X10_K_SEARCH_CAP'):
        env.pop(key, None)
    if args.expect_exhaustion:
        env.update(X10_SEARCH_CAP='1', X10_SEARCH_CAP_GRAPHS='9')
    elif args.expected_fallbacks:
        env.update(X10_SEARCH_CAP='1', X10_SEARCH_CAP_GRAPHS=str(args.expected_fallbacks))
    metrics = []
    start = time.monotonic()
    try:
        with (args.out / 'miner-stdout.log').open('wb') as stdout, (args.out / 'miner-stderr.log').open('wb') as stderr:
            p = subprocess.Popen([str(args.exe), '--run', '--config', str(config_path), '--output', 'json'],
                                 cwd=args.out, env=env, stdout=stdout, stderr=stderr)
            try:
                while p.poll() is None:
                    telemetry = sample()
                    telemetry['elapsed_s'] = time.monotonic() - start
                    metrics.append(telemetry)
                    if telemetry['temperature.gpu'] >= 80 or time.monotonic() - start > args.duration + 20:
                        raise RuntimeError('thermal safety or duration limit')
                    try:
                        p.wait(timeout=1)
                    except subprocess.TimeoutExpired:
                        pass
            finally:
                if p.poll() is None:
                    # This PID and child tree were created by this fixture only.
                    subprocess.run(['taskkill', '/PID', str(p.pid), '/T', '/F'], timeout=15, check=False)
                    p.wait(timeout=15)
    finally:
        proxy.close()
        pool.close()
        snapshot = pool.snapshot()
        (args.out / 'pool.json').write_text(json.dumps(snapshot, indent=2))
        (args.out / 'telemetry.json').write_text(json.dumps(metrics, indent=2))
    session = {}
    for line in (args.out / 'miner-stdout.log').read_text(encoding='utf-8', errors='replace').splitlines():
        if line.startswith('{'):
            try:
                obj = json.loads(line)
            except ValueError:
                continue
            if 'reason' in obj and 'connections' in obj:
                session = obj
    guardian, health = parse_events(
        (args.out / 'miner-stderr.log').read_text(encoding='utf-8', errors='replace'))
    if args.expect_exhaustion:
        validate_exhaustion(p.returncode, guardian, health, snapshot.get('failure'))
        submits = snapshot['submits']
        if any(s['outcome'] != 'ok' or s['pre_pow'] is None for s in submits):
            raise RuntimeError('unexpected fixture share in exhaustion probe')
        (args.out / 'exhaustion-summary.json').write_text(json.dumps({'exit': p.returncode, 'guardian': guardian,
            'health': health, 'submissions': len(submits)}, indent=2))
    else:
        submits = validate_session(session, snapshot, p.returncode, args.duration,
                                   time.monotonic() - start, proxy.accepted, proxy.drop_confirmed,
                                   args.expected_fallbacks, guardian)
    with (args.out / 'submitted-proofs.txt').open('w', encoding='utf-8') as stream:
        for s in submits:
            stream.write(f'{s["pre_pow"]} {s["nonce"]} {",".join(map(str,s["pow"]))}\n')
    if args.expect_exhaustion:
        print(json.dumps({'exit': p.returncode, 'guardian': guardian}))
        return
    summary = {'exit': p.returncode, 'connections': session.get('connections'), 'reconnects': session.get('reconnects'),
               'pool_connections': snapshot['connections'], 'proxy_connections': proxy.accepted,
               'drop_confirmed': proxy.drop_confirmed, 'elapsed_seconds': session.get('elapsed_seconds'),
               'reason': session.get('reason'), 'guardian_restarts': guardian.get('restarts'), 'guardian_hangs': guardian.get('hangs'),
               'jobs': len(snapshot['jobs']), 'replacements': session.get('replacements'),
               'submissions': len(submits), 'accepted': session.get('accepted'), 'rejected': session.get('rejected'),
               'remote_stale': session.get('remote_stale'), 'stale_dropped': session.get('stale_dropped'),
               'lost_submissions': session.get('lost_submissions'), 'timeouts': session.get('timeouts'),
               'protocol_errors': session.get('protocol_errors'),
               'solver_retries': session.get('solver_retries'), 'solver_fallbacks': session.get('solver_fallbacks'),
               'solver_fault_mask': session.get('solver_fault_mask'),
               'pool_failure': snapshot['failure'], 'seconds': time.monotonic()-start}
    (args.out / 'summary.json').write_text(json.dumps(summary, indent=2))
    print(json.dumps(summary))


if __name__ == '__main__':
    main()
