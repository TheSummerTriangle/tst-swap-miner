#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bounded localhost-only Swap wire simulation; no node, wallet or public pool.
Accepts only the retained reduced fixture, not arbitrary/mainnet proofs.
"""
import argparse
import json
import pathlib
import socket
import threading
import time

FIXTURE = pathlib.Path(__file__).resolve().parents[1] / 'tests/fixtures/reduced-10-v1.txt'
SCENARIOS = ('accept', 'canary', 'reject', 'stale', 'replace', 'reconnect', 'disconnect',
             'malformed', 'oversized', 'auth-reject', 'login-capacity', 'timeout', 'fragmented',
             'job-on-login', 'job-params', 'wide', 'mainnet', 'no-job', 'no-solution',
             'lost-ack', 'live-fixture', 'delay', 'flood')
TRANSCRIPT = (pathlib.Path(__file__).resolve().parents[1] / 'tests/fixtures/micropool-reject.jsonl').read_text().splitlines()

def job(job_id='mock-A', wide=False, mainnet=False):
    seed, nonce, proof = FIXTURE.read_text().splitlines()
    return {'algo': 'cuckaroo', 'edgebits': 29 if mainnet else 10, 'proofsize': 32,
            'noncebytes': 4, 'height': 9007199254740993 if wide else 123,
            'job_id': 18446744073709551615 if wide else job_id, 'difficulty': 1,
            'pre_pow': (b'TST Miner synthetic Cuckaroo29s v1' + int(seed).to_bytes(8, 'little')).hex(),
            'tst_synthetic': not mainnet, 'tst_seed': int(seed), 'tst_nonce': int(nonce)}

class MockPool:
    def __init__(self, scenario='accept', lifetime=6, port=0):
        if scenario not in SCENARIOS or not 0 < lifetime <= 15:
            raise ValueError('invalid bounded mock configuration')
        self.scenario, self.deadline = scenario, time.monotonic()+lifetime
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(('127.0.0.1', port))
        self.listener.listen(2)
        self.listener.settimeout(.1)
        self.port = self.listener.getsockname()[1]
        self.stop = threading.Event()
        self.events = []
        self.connected = threading.Event()
        self.connections = 0
        self.accept_times = []
        self.failure = None

    def send(self, connection, message):
        payload = (json.dumps(message, separators=(',', ':'))+'\n').encode()
        if self.scenario == 'fragmented':
            for i in range(0, len(payload), 31):
                connection.sendall(payload[i:i+31])
        else:
            connection.sendall(payload)

    def response(self, request, result, method=None, error=None):
        return {'jsonrpc': '2.0', 'id': request['id'], 'method': method or request['method'],
                'result': result, 'error': error}

    def handle(self, connection, number):
        connection.settimeout(.1)
        buffer = b''
        authenticated = False
        active = None
        while not self.stop.is_set() and time.monotonic() < self.deadline:
            try:
                data = connection.recv(4096)
            except socket.timeout:
                continue
            if not data:
                return
            buffer += data
            if len(buffer) > 16384:
                raise ValueError('mock request bound exceeded')
            while b'\n' in buffer:
                line, buffer = buffer.split(b'\n', 1)
                request = json.loads(line)
                if len(self.events) >= 128:
                    raise ValueError('mock transcript bound exceeded')
                self.events.append({'connection': number, 'method': request['method'], 'id': request['id']})
                method = request['method']
                if method == 'login':
                    if self.scenario == 'timeout':
                        continue
                    if self.scenario == 'malformed':
                        connection.sendall(b'{invalid-json}\n')
                        return
                    if self.scenario == 'oversized':
                        connection.sendall(b'x'*16385+b'\n')
                        return
                    if self.scenario == 'disconnect' or (self.scenario == 'reconnect' and number == 1):
                        return
                    credentials = request['params']
                    if self.scenario == 'live-fixture':
                        if credentials.get('login') != 'tst-wire-fixture.1' or credentials.get('pass') != 'x':
                            raise ValueError('live fixture credentials mismatch')
                        reply = json.loads(TRANSCRIPT[1])
                        reply['id'] = request['id']
                        self.send(connection, reply)
                        active = json.loads(TRANSCRIPT[3])['result']
                        authenticated = True
                        continue
                    if self.scenario == 'canary':
                        authenticated = True
                        self.send(connection, self.response(request, 'ok'))
                        continue
                    if self.scenario == 'login-capacity' and self.connections <= 2:
                        self.send(connection, self.response(request, None, error={'code': -32508, 'message': 'session limit or identity capacity exhausted'}))
                        continue
                    if self.scenario == 'auth-reject' or credentials.get('login') != 'offline' or credentials.get('pass') != 'test-only':
                        self.send(connection, self.response(request, None, error={'code': -32504, 'message': 'invalid login'}))
                        continue
                    authenticated = True
                    if self.scenario == 'job-on-login':
                        active = job()
                        self.send(connection, self.response(request, active, method='getjobtemplate'))
                    else:
                        self.send(connection, self.response(request, 'ok'))
                elif method == 'getjobtemplate':
                    if not authenticated:
                        raise ValueError('client requested work before authentication')
                    if self.scenario == 'live-fixture':
                        reply = json.loads(TRANSCRIPT[3])
                        reply['id'] = request['id']
                        self.send(connection, reply)
                        active = reply['result']
                        continue
                    if self.scenario == 'no-job':
                        continue
                    active = job(wide=self.scenario == 'wide', mainnet=self.scenario == 'mainnet')
                    if self.scenario == 'no-solution': active['tst_nonce'] = 0
                    if self.scenario == 'delay':
                        time.sleep(max(0.0, min(0.35, self.deadline - time.monotonic())))
                    message = self.response(request, active)
                    if self.scenario == 'job-params':
                        message.pop('result')
                        message['method'] = 'job'
                        message['params'] = active
                    if self.scenario == 'flood':
                        duplicate = json.dumps({'jsonrpc': '2.0', 'id': 'Stratum', 'method': 'job',
                                                'params': active}, separators=(',', ':'))+'\n'
                        connection.sendall((json.dumps(message, separators=(',', ':'))+'\n'+duplicate*40).encode())
                    elif self.scenario == 'replace':
                        old = json.dumps(message, separators=(',', ':'))+'\n'
                        duplicate = json.dumps({'method': 'job', 'params': active}, separators=(',', ':'))+'\n'
                        active = job('mock-B')  # same height/pre_pow, different job identity
                        new = json.dumps({'jsonrpc': '2.0', 'id': 'Stratum', 'method': 'job', 'params': active}, separators=(',', ':'))+'\n'
                        # Put the replacement beyond one client's 16-frame read batch.
                        connection.sendall((old+duplicate*16+new).encode())
                    else:
                        self.send(connection, message)
                elif method == 'keepalived':
                    reply = self.response(request, {'status': 'KEEPALIVED'})
                    del reply['method']
                    self.send(connection, reply)
                elif method == 'submit':
                    if not authenticated or active is None:
                        raise ValueError('unauthenticated submission')
                    params = request['params']
                    seed, nonce, proof = FIXTURE.read_text().splitlines()
                    expected = [int(edge) for edge in proof.split(',')]
                    valid = (params.get('job_id') == active['job_id'] and type(params.get('job_id')) is type(active['job_id'])
                             and params.get('height') == active['height'] and params.get('nonce') == int(nonce)
                             and params.get('pow') == expected and params.get('edge_bits') == 10)
                    self.events[-1].update(job_id=params.get('job_id'), height=params.get('height'), valid=valid)
                    if self.scenario == 'lost-ack' and number == 1: return
                    if not valid or self.scenario == 'reject':
                        self.send(connection, self.response(request, None, error={'code': -32502, 'message': 'wrong hash'}))
                    else:
                        self.send(connection, self.response(request, 'stale' if self.scenario == 'stale' else 'ok'))
                else:
                    raise ValueError('unknown client method')

    def serve(self):
        try:
            while not self.stop.is_set() and time.monotonic() < self.deadline and self.connections < 4:
                try:
                    connection, address = self.listener.accept()
                except socket.timeout:
                    continue
                self.connections += 1
                self.connected.set()
                self.accept_times.append(time.monotonic())
                with connection:
                    try:
                        self.handle(connection, self.connections)
                    except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                        pass
        except Exception as exc:
            self.failure = exc
        finally:
            self.listener.close()

    def close(self):
        self.stop.set()

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--scenario', choices=SCENARIOS, default='accept')
    parser.add_argument('--port', type=int, default=0)
    parser.add_argument('--lifetime', type=int, default=10)
    args = parser.parse_args()
    if args.port in (19949, 19950, 19951) or not 0 <= args.port <= 65535:
        parser.error('choose an ephemeral/non-node pool port')
    pool = MockPool(args.scenario, args.lifetime, args.port)
    print(json.dumps({'offline': True, 'host': '127.0.0.1', 'port': pool.port, 'scenario': args.scenario}), flush=True)
    try:
        pool.serve()
    except KeyboardInterrupt:
        pool.close()
    if pool.failure:
        raise pool.failure
