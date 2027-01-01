# SPDX-License-Identifier: GPL-3.0-or-later
"""Actual loopback sockets, bounded reduced jobs, no external services/daemon."""
import importlib.util
import json
import os
import pathlib
import signal
import socket
import subprocess
import sys
import threading
import time

root = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('tst_mock_pool', root/'tools/mock_pool.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
cli, protocol_test = sys.argv[1:]
checks = 0

def check(ok, why):
    global checks
    checks += 1
    if not ok:
        raise AssertionError(why)

def run(*args):
    return subprocess.run([cli, *args], capture_output=True, text=True, timeout=8)

def session(scenario, extra=()):
    pool = module.MockPool(scenario, lifetime=6)
    thread = threading.Thread(target=pool.serve, daemon=True)
    thread.start()
    try:
        r = run('--run', '--port', str(pool.port), '--max-reconnects', '0', *extra)
        check(r.stdout.startswith('{'), f'{scenario}: no session report: {r.stderr}')
        report = json.loads(r.stdout)
        check(report['offline'] and report['mainnet_validation'] is False, 'simulation label missing')
        check('dev_fee=0%' in r.stderr, f'{scenario}: visible zero dev-fee line missing')
        check(report.get('dev_fee_percent') == 0, f'{scenario}: report dev-fee field missing')
        check(report.get('solutions', 0) >= report['submissions'],
              f'{scenario}: solution/share counters do not reconcile')
        return r.returncode, report, pool.events
    finally:
        pool.close()
        thread.join(timeout=2)
        check(not thread.is_alive(), 'mock server leaked')
        if pool.failure:
            raise pool.failure

for args in [(), ('--help',)]:
    r=run(*args)
    check(r.returncode==0 and 'OFFLINE' in r.stdout and not r.stdout.startswith('{'), 'CLI launch started work')
    check('--cpu-workers' in r.stdout, 'CPU worker flag missing from help')
    check('--coin xwp' in r.stdout, 'Swap coin selection missing from help')
for args in [('--port','44444'), ('--run','--port','19950'), ('--run','--port','19949'),
             ('--run','--port','65536'), ('--run','--port','44444','--duration-ms','5001'),
             ('--run','--port','44444','--max-reconnects','4'), ('--run','--port','44444','--host','198.51.100.1'),
             ('--run','--run'), ('--run','--port','44444','--cpu-workers','0'),
             ('--run','--port','44444','--cpu-workers','4'), ('--run','--port','44444','--cpu-workers','3'),
             ('--run','--port','44444','--workers','3'),
             ('--run','--port','44444','--pool-failover','3'),
             ('--run','--port','44444','--cpu-workers','2','--workers','3')]:
    check(run(*args).returncode==2,'unsafe/bad session CLI accepted')
for args in [('--pool', '127.0.0.1:14650', '--login', 'fixture'),
             ('--run', '--pool', '127.0.0.1:14650'),
             ('--run', '--pool', '127.0.0.1:14650', '--port', '14650', '--login', 'fixture')]:
    check(run(*args).returncode == 2, 'pool mode accepted an incomplete or ambiguous invocation')
for args in [('--coin',), ('--coin', 'unknown'), ('--coin', 'xwp', '--coin', 'xwp')]:
    r=run('--run', '--port', '44444', *args)
    check(r.returncode == 2 and any(msg in r.stderr for msg in ("unknown coin", "duplicate option", "missing value")),
          'invalid coin selection accepted')
    check(not r.stdout and 'dev_fee=0%' not in r.stderr, 'invalid coin selection reached session startup')
code, report, events=session('accept', ('--coin', 'xwp'))
check(code == 0 and report['accepted'] == 1 and any(event['method'] == 'submit' and event['valid'] for event in events),
      'explicit XWP selection changed the Swap session')
check([event['method'] for event in events] == ['login', 'getjobtemplate', 'submit'],
      'quiet healthy chain emitted additional protocol traffic')
for scenario in ['accept','fragmented','job-on-login','job-params','wide','replace','delay','flood']:
    code, report, events=session(scenario)
    check(code==0 and report['accepted']==1 and report['submissions']==1, f'{scenario}: accepted lifecycle failed {report}')
    check(report['authentications']==1 and report['graphs_completed']>=1, 'solver/auth not integrated')
    submits=[e for e in events if e['method']=='submit']
    check(len(submits)==1 and submits[0]['valid'], 'mock received invalid/replayed proof')
    if scenario=='replace':
        check(report['jobs']==2 and report['replacements']==1 and submits[0]['job_id']=='mock-B','old job submitted after replacement')
        check(report['duplicate_jobs']==16 and report['graphs_started']==1, 'pending replacement started superseded work')
    if scenario=='wide':
        check(submits[0]['job_id']==18446744073709551615 and submits[0]['height']==9007199254740993,'wide values rounded')
    if scenario=='flood':
        check(report['duplicate_jobs']==40 and report['replacements']==0,'duplicate job flood not bounded')
        check(report['protocol_errors']==0 and report['timeouts']==0,'bounded duplicate flood caused a fault')
for scenario in ['reject','stale']:
    code, report, _=session(scenario)
    check(code==0 and report['accepted']==0 and report['rejected' if scenario=='reject' else 'remote_stale']==1, 'negative reply misclassified')
for scenario in ['malformed','oversized']:
    code, report, _=session(scenario)
    check(code==3 and report['protocol_errors']==1 and report['graphs_started']==0, 'malformed frame was used')
code, report, _=session('auth-reject')
check(code==3 and report['authentication_failures']==1 and report['reconnects']==0,'authentication rejection retried')
# Known temporary login capacity (-32508) is retried with bounded backoff,
# while genuine invalid credentials above remain a permanent auth failure.
pool=module.MockPool('login-capacity', lifetime=6)
thread=threading.Thread(target=pool.serve, daemon=True);thread.start()
try:
    r=subprocess.run([cli,'--run','--port',str(pool.port),'--max-reconnects','3'],
                     capture_output=True,text=True,timeout=8)
    check(r.stdout.startswith('{'),f'login-capacity: no session report: {r.stderr}')
    j=json.loads(r.stdout)
    check(r.returncode==0 and j['accepted']==1 and j['submissions']==1 and
          j['connections']==3 and j['reconnects']==2 and
          j['authentication_failures']==0 and j['protocol_errors']==0 and
          j['timeouts']==0,
          f'login capacity did not recover with bounded retries: {j}')
    gaps=[pool.accept_times[i+1]-pool.accept_times[i]
          for i in range(len(pool.accept_times)-1)]
    check(len(gaps)==2 and 0.15 <= gaps[0] <= 0.8 and 0.30 <= gaps[1] <= 1.2 and
          gaps[1] >= gaps[0],
          f'login capacity backoff was not bounded/growing: {gaps}')
finally:
    pool.close();thread.join(timeout=2)
    check(not thread.is_alive(),'login-capacity mock leaked')
    if pool.failure:raise pool.failure
code, report, _=session('timeout',('--response-timeout-ms','100'))
check(code==3 and report['timeouts']==1 and report['graphs_started']==0,'response timeout failed')
code, report, _=session('delay',('--response-timeout-ms','100'))
check(code==3 and report['timeouts']==1 and report['graphs_started']==0,'delayed response ignored the timeout')
code, report, _=session('no-job',('--response-timeout-ms','100'))
check(code==3 and report['timeouts']==1 and report['authentications']==1,'job timeout failed')
code, report, _=session('no-solution')
check(code==3 and report['reason']=='graph_limit' and report['graphs_completed']==4 and report['submissions']==0,'bounded nonce iteration failed')
check(report['solutions']==0,'no-solution session reported a solution')
code, report, _=session('disconnect')
check(code==3 and report['accepted']==0 and report['graphs_started']==0,'disconnect failed')
code, report, _=session('mainnet')
check(code==3 and report['reason']=='mainnet_execution_disabled' and report['graphs_started']==0,'mainnet work executed')
# Reconnect once with a new request ID space; do not replay old submissions.
pool=module.MockPool('reconnect', lifetime=6)
thread=threading.Thread(target=pool.serve, daemon=True);thread.start()
try:
    r=run('--run','--port',str(pool.port),'--max-reconnects','1')
    j=json.loads(r.stdout)
    check(r.returncode==0 and j['accepted']==1 and j['reconnects']==1 and j['connections']==2,'bounded reconnect failed')
    ids=[e['id'] for e in pool.events]
    check(len(ids)==len(set(ids)),'request IDs reused across reconnect')
finally:
    pool.close();thread.join(timeout=2)
    check(not thread.is_alive(),'reconnect mock leaked')
    if pool.failure:raise pool.failure
# A received proof with a lost acknowledgment must not be recomputed/replayed.
pool=module.MockPool('lost-ack', lifetime=6)
thread=threading.Thread(target=pool.serve, daemon=True);thread.start()
try:
    r=run('--run','--port',str(pool.port),'--max-reconnects','1','--shares','2')
    j=json.loads(r.stdout)
    check(r.returncode==3 and j['reason']=='graph_limit' and j['lost_submissions']==1 and j['submissions']==1,
          'unacknowledged proof was replayed or lost outcome misclassified')
    check(len([e for e in pool.events if e['method']=='submit'])==1,'proof duplicated after reconnect')
finally:
    pool.close();thread.join(timeout=2)
    check(not thread.is_alive(),'lost-ack mock leaked')
    if pool.failure:raise pool.failure
# A locally bound, non-listening socket reliably refuses connects without any public traffic.
with socket.socket() as unused:
    unused.bind(('127.0.0.1',0))
    r=run('--run','--port',str(unused.getsockname()[1]),'--max-reconnects','2')
    j=json.loads(r.stdout)
    check(r.returncode==3 and j['connections']==3 and j['reconnects']==2,'retry budget not enforced')
# Interrupt a genuinely idle local session and confirm prompt cooperative cleanup.
if os.name=='posix':
    pool=module.MockPool('timeout', lifetime=6)
    thread=threading.Thread(target=pool.serve, daemon=True);thread.start()
    proc=subprocess.Popen([cli,'--run','--port',str(pool.port),'--duration-ms','3000'],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
    try:
        check(pool.connected.wait(1),'cancellation mock not connected')
        proc.send_signal(signal.SIGINT)
        stdout,stderr=proc.communicate(timeout=3)
        check(proc.returncode==130 and json.loads(stdout)['reason']=='cancelled','SIGINT did not cancel session')
    finally:
        if proc.poll() is None:proc.kill();proc.wait()
        pool.close();thread.join(timeout=2)
        check(not thread.is_alive(),'cancellation mock leaked')
# Replay an actual micropool login and job over the live transport with a
# recording backend. No CUDA work or external socket is needed for this test.
recording = (root/'tests/fixtures/micropool-reject.jsonl').read_bytes().splitlines(keepends=True)
for mode in ('--test-live-transport', '--test-live-pipeline', '--test-live-pipeline-drop',
             '--test-live-pipeline-fault'):
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.settimeout(4)
        listener.listen(1)
        port = listener.getsockname()[1]
        with subprocess.Popen([protocol_test, mode, str(port)],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
            try:
                connection, _ = listener.accept()
                with connection, connection.makefile('rb') as stream:
                    connection.settimeout(3)
                    for request, reply in [(recording[0], recording[1]), (recording[2], recording[3])]:
                        check(stream.readline() == request, 'live transport diverged from captured request')
                        connection.sendall(reply)
                    stdout, stderr = proc.communicate(timeout=4)
                    check(proc.returncode == 0, f'live dispatch failed: {stdout} {stderr}')
                    if mode.endswith('fault'):
                        check('SOLVER_FAULT' in stdout, 'solver fault was not reported')
            finally:
                if proc.poll() is None:
                    proc.kill()
# Exercise unlimited and explicit sessions against a loopback replay. For the
# reconnect case, let each connection do productive work before closing it.
for mode, connections in [('--test-pool-duration', 1), ('--test-pool-day', 1),
                          ('--test-pool-reconnect', 4), ('--test-pool-headers', 1)]:
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.settimeout(5)
        listener.listen(1)
        with subprocess.Popen([protocol_test, mode, str(listener.getsockname()[1])],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
            try:
                for index in range(connections):
                    connection, _ = listener.accept()
                    with connection, connection.makefile('rb') as stream:
                        connection.settimeout(3)
                        for reply in (recording[1], recording[3]):
                            request = json.loads(stream.readline())
                            response = json.loads(reply)
                            check(request['method'] == response['method'], 'replay request method changed')
                            response['id'] = request['id']
                            connection.sendall(json.dumps(response).encode() + b'\n')
                        if mode == '--test-pool-reconnect':
                            check(proc.stdout.readline().strip() == 'job', 'reconnected job did not execute')
                            if index + 1 < connections:
                                time.sleep(0.05)
                                continue
                        if mode == '--test-pool-headers':
                            check(proc.stdout.readline().strip() == 'job', 'initial header did not execute')
                            for height in range(1, 1100):
                                response['jsonrpc'] = '2.o'
                                response['result']['pre_pow'] = f'{height:08x}' + response['result']['pre_pow'][8:]
                                connection.sendall(json.dumps(response).encode() + b'\n')
                                check(proc.stdout.readline().strip() == 'job', 'header churn stopped work')
                        stdout, stderr = proc.communicate(timeout=4)
                        check(proc.returncode == 0, f'{mode}: {stdout} {stderr}')
            finally:
                if proc.poll() is None:
                    proc.kill()

for error_code in (-32506, -32508):
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.settimeout(5)
        listener.listen(1)
        port = listener.getsockname()[1]
        with subprocess.Popen([protocol_test, '--test-pool-pause-pipeline', str(port)],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
            try:
                connection, _ = listener.accept()
                with connection, connection.makefile('rb') as stream:
                    connection.settimeout(3)
                    request = json.loads(stream.readline())
                    check(request['method'] == 'login', 'pause: login missing')
                    login = json.loads(recording[1])
                    login['id'] = request['id']
                    connection.sendall(json.dumps(login).encode() + b'\n')
                    request = json.loads(stream.readline())
                    check(request['method'] == 'getjobtemplate', 'pause: job request missing')
                    error = {'jsonrpc': '2.0', 'id': request['id'],
                             'method': 'getjobtemplate',
                             'error': {'code': error_code, 'message': 'temporary no work'}}
                    connection.sendall(json.dumps(error).encode() + b'\n')
                    connection.settimeout(0.15)
                    try:
                        extra = connection.recv(4096)
                        check(not extra, f'pause {error_code}: client sent traffic while waiting')
                    except socket.timeout:
                        pass
                    listener.settimeout(0.05)
                    try:
                        extra_connection, _ = listener.accept()
                        extra_connection.close()
                        check(False, f'pause {error_code}: client reconnected while waiting')
                    except socket.timeout:
                        pass
                    connection.settimeout(3)
                    fresh = json.loads(recording[3])['result']
                    push = {'jsonrpc': '2.o', 'id': 'Stratum',
                            'method': 'getjobtemplate', 'result': fresh}
                    connection.sendall(json.dumps(push).encode() + b'\n')
                    stdout, stderr = proc.communicate(timeout=4)
                    check(proc.returncode == 0, f'pause {error_code} resume failed: {stdout} {stderr}')
            finally:
                if proc.poll() is None:
                    proc.kill()

with socket.socket() as listener:
    listener.bind(('127.0.0.1', 0))
    listener.settimeout(5)
    listener.listen(1)
    port = listener.getsockname()[1]
    fixture_path = root / 'tests/fixtures/swap-mainnet-16276124.txt'
    header = fixture_path.read_text().splitlines()[0]
    with subprocess.Popen([protocol_test, '--test-pool-stale-pipeline', str(port),
                           str(fixture_path)],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
        try:
            connection, _ = listener.accept()
            with connection, connection.makefile('rb') as stream:
                connection.settimeout(3)
                request = json.loads(stream.readline())
                check(request['method'] == 'login', 'stale pipeline: login missing')
                login = json.loads(recording[1])
                login['id'] = request['id']
                connection.sendall(json.dumps(login).encode() + b'\n')
                request = json.loads(stream.readline())
                check(request['method'] == 'getjobtemplate', 'stale pipeline: job request missing')
                active = {'algo': 'cuckaroo', 'edgebits': 29, 'proofsize': 32,
                          'noncebytes': 4, 'difficulty': 1, 'height': 16276148,
                          'job_id': 'stale-A', 'pre_pow': header}
                job_reply = {'jsonrpc': '2.0', 'id': request['id'],
                             'method': 'getjobtemplate', 'result': active, 'error': None}
                connection.sendall(json.dumps(job_reply).encode() + b'\n')
                request = json.loads(stream.readline())
                check(request['method'] == 'submit', 'stale pipeline: submit missing')
                stale = {'id': request['id'], 'jsonrpc': '2.0', 'method': 'submit',
                         'result': 'stale', 'error': None}
                connection.sendall(json.dumps(stale).encode() + b'\n')
                connection.settimeout(0.10)
                try:
                    extra = connection.recv(4096)
                    check(not extra, 'stale pipeline: client sent traffic while invalidated')
                except socket.timeout:
                    pass
                connection.settimeout(3)
                fresh = dict(active, job_id='stale-B')
                push = {'jsonrpc': '2.o', 'id': 'Stratum',
                        'method': 'getjobtemplate', 'result': fresh}
                connection.sendall(json.dumps(push).encode() + b'\n')
                stdout, stderr = proc.communicate(timeout=4)
                check(proc.returncode == 0, f'stale pipeline resume failed: {stdout} {stderr}')
        finally:
            if proc.poll() is None:
                proc.kill()

with socket.socket() as listener:
    listener.bind(('127.0.0.1', 0))
    listener.settimeout(5)
    listener.listen(1)
    port = listener.getsockname()[1]
    with subprocess.Popen([protocol_test, '--test-supervise-idle', str(port)],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
        try:
            connection, _ = listener.accept()
            with connection, connection.makefile('rb') as stream:
                connection.settimeout(3)
                request = json.loads(stream.readline())
                check(request['method'] == 'login', 'idle watchdog: login missing')
                login = json.loads(recording[1])
                login['id'] = request['id']
                connection.sendall(json.dumps(login).encode() + b'\n')
                request = json.loads(stream.readline())
                check(request['method'] == 'getjobtemplate', 'idle watchdog: job request missing')
                error = {'jsonrpc': '2.0', 'id': request['id'],
                         'method': 'getjobtemplate',
                         'error': {'code': -32506, 'message': 'no job available'}}
                connection.sendall(json.dumps(error).encode() + b'\n')
                connection.settimeout(0.2)
                deadline = time.monotonic() + 1.6
                while time.monotonic() < deadline:
                    try:
                        extra = connection.recv(4096)
                        check(False, 'idle watchdog: child sent traffic or closed during pause')
                    except socket.timeout:
                        pass
                connection.settimeout(3)
                fresh = json.loads(recording[3])['result']
                push = {'jsonrpc': '2.o', 'id': 'Stratum',
                        'method': 'getjobtemplate', 'result': fresh}
                connection.sendall(json.dumps(push).encode() + b'\n')
                stdout, stderr = proc.communicate(timeout=6)
                check(proc.returncode == 0, f'idle watchdog recovery failed: {stdout} {stderr}')
        finally:
            if proc.poll() is None:
                proc.kill()

with socket.socket() as listener:
    listener.bind(('127.0.0.1', 0))
    listener.settimeout(5)
    listener.listen(1)
    port = listener.getsockname()[1]
    with subprocess.Popen([protocol_test, '--test-supervise-active-hang', str(port)],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
        try:
            connection, _ = listener.accept()
            with connection, connection.makefile('rb') as stream:
                connection.settimeout(3)
                request = json.loads(stream.readline())
                check(request['method'] == 'login', 'active hang: login missing')
                login = json.loads(recording[1])
                login['id'] = request['id']
                connection.sendall(json.dumps(login).encode() + b'\n')
                request = json.loads(stream.readline())
                check(request['method'] == 'getjobtemplate', 'active hang: job request missing')
                job_reply = json.loads(recording[3])
                job_reply['id'] = request['id']
                connection.sendall(json.dumps(job_reply).encode() + b'\n')
                try:
                    stream.readline()
                except socket.timeout:
                    pass
                except (ConnectionResetError, ConnectionAbortedError):
                    # The watchdog terminates the hung Windows child abortively,
                    # so the peer socket can be reset instead of closed cleanly.
                    pass
            stdout, stderr = proc.communicate(timeout=8)
            check(proc.returncode == 0, f'active hang watchdog recovery failed: {stdout} {stderr}')
        finally:
            if proc.poll() is None:
                proc.kill()

with socket.socket() as listener:
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(('127.0.0.1', 0))
    listener.listen(16)
    listener.settimeout(0.1)
    port = listener.getsockname()[1]
    with subprocess.Popen([protocol_test, '--test-supervise-reconnect', str(port)],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
        times = []
        try:
            deadline = time.monotonic() + 1.0
            while time.monotonic() < deadline:
                try:
                    connection, _ = listener.accept()
                except socket.timeout:
                    continue
                times.append(time.monotonic())
                connection.close()
            listener.settimeout(5)
            connection, _ = listener.accept()
            with connection, connection.makefile('rb') as stream:
                connection.settimeout(3)
                request = json.loads(stream.readline())
                check(request['method'] == 'login', 'reconnect recovery: login missing')
                login = json.loads(recording[1])
                login['id'] = request['id']
                connection.sendall(json.dumps(login).encode() + b'\n')
                request = json.loads(stream.readline())
                check(request['method'] == 'getjobtemplate', 'reconnect recovery: job request missing')
                job_reply = json.loads(recording[3])
                job_reply['id'] = request['id']
                connection.sendall(json.dumps(job_reply).encode() + b'\n')
                stdout, stderr = proc.communicate(timeout=8)
                check(proc.returncode == 0, f'reconnect recovery failed: {stdout} {stderr}')
            check(len(times) >= 3, 'outage did not exceed the previous reconnect budget')
            gaps = [times[index + 1] - times[index] for index in range(len(times) - 1)]
            check(all(gap >= 0.12 for gap in gaps) and gaps[-1] >= 0.35 and len(times) <= 6,
                  f'reconnect backoff or frequency out of bounds: {gaps}')
        finally:
            if proc.poll() is None:
                proc.kill()

for kind, scenario in [('auth', 'auth-reject'), ('protocol', 'malformed')]:
    pool = module.MockPool(scenario, lifetime=6)
    thread = threading.Thread(target=pool.serve, daemon=True)
    thread.start()
    try:
        r = subprocess.run([protocol_test, '--test-permanent-error-child', str(pool.port), kind],
                           capture_output=True, text=True, timeout=8)
        check(r.returncode == 0, f'permanent single {kind} retried: {r.stdout} {r.stderr}')
    finally:
        pool.close(); thread.join(timeout=2)
        check(not thread.is_alive(), 'permanent mock leaked')
        if pool.failure: raise pool.failure

for kind, scenario in [('auth', 'auth-reject'), ('protocol', 'malformed')]:
    primary = module.MockPool(scenario, lifetime=6)
    backup = module.MockPool(scenario, lifetime=6)
    primary_thread = threading.Thread(target=primary.serve, daemon=True)
    backup_thread = threading.Thread(target=backup.serve, daemon=True)
    primary_thread.start(); backup_thread.start()
    try:
        r = subprocess.run([protocol_test, '--test-failover-permanent', kind,
                            str(primary.port), str(backup.port)],
                           capture_output=True, text=True, timeout=8)
        check(r.returncode == 0, f'permanent failover {kind} retried: {r.stdout} {r.stderr}')
    finally:
        primary.close(); backup.close()
        primary_thread.join(timeout=2); backup_thread.join(timeout=2)
        check(not primary_thread.is_alive() and not backup_thread.is_alive(),
              'permanent failover mock leaked')
        if primary.failure: raise primary.failure
        if backup.failure: raise backup.failure

# Ordered-pool failover: primary disconnect -> live-fixture backup, then
# primary -> transient backup -> primary (cyclic fallback).
for primary_scenario, backup_scenario, mode in [
        ('disconnect', 'live-fixture', '--test-failover'),
        ('disconnect', 'disconnect', '--test-failover-wrap')]:
    primary = module.MockPool(primary_scenario, lifetime=10)
    backup = module.MockPool(backup_scenario, lifetime=10)
    primary_thread = threading.Thread(target=primary.serve, daemon=True)
    backup_thread = threading.Thread(target=backup.serve, daemon=True)
    primary_thread.start(); backup_thread.start()
    try:
        r = subprocess.run([protocol_test, mode, str(primary.port), str(backup.port)],
                           capture_output=True, text=True, timeout=15)
        check(r.returncode == 0, f'{mode}: failover failed: {r.stdout} {r.stderr}')
    finally:
        primary.close(); backup.close()
        primary_thread.join(timeout=2); backup_thread.join(timeout=2)
        check(not primary_thread.is_alive() and not backup_thread.is_alive(), 'failover mock leaked')
        if primary.failure: raise primary.failure
        if backup.failure: raise backup.failure

print(f'PASS: {checks} socket/CLI assertions; all test endpoints literal loopback')
