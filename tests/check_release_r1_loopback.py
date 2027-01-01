# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic negative controls for the release qualification gate."""
import copy
import json
import socket
import sys
from pathlib import Path
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parent))
from miner_rel_002_loopback import (FirstConnectionDropProxy, parse_events, validate_exhaustion,
                                    validate_session)


class LoopbackContract(unittest.TestCase):
    def setUp(self):
        self.session = dict(reason='duration_limit', elapsed_seconds=74.9, connections=2,
                            reconnects=1, replacements=3, submissions=2, accepted=2,
                            rejected=0, remote_stale=0, lost_submissions=0, timeouts=0,
                            protocol_errors=0, authentication_failures=0, share_queue_full=0,
                            solver_retries=0, solver_fallbacks=0, solver_fault_mask=0)
        self.pool = dict(connections=2, failure=None, jobs={'1': {}, '2': {}, '3': {}},
                         submits=[dict(pre_pow='fixture', nonce=1, pow=[1], outcome='ok', connection=1),
                                  dict(pre_pow='fixture', nonce=2, pow=[2], outcome='ok', connection=2)])

    def validate(self, session=None, pool=None, **overrides):
        args = dict(returncode=0, duration=75, wall_seconds=75.2, proxy_connections=2, drop_confirmed=True,
                    guardian=dict(reason='duration_limit', restarts=0, hangs=0))
        args.update(overrides)
        return validate_session(self.session if session is None else session,
                                self.pool if pool is None else pool, **args)

    def test_complete(self):
        self.assertEqual(len(self.validate()), 2)

    def test_terminal_fields(self):
        for key, val in dict(reason='graph_limit', elapsed_seconds=20, connections=1, reconnects=0,
                             accepted=1, submissions=3, lost_submissions=1, timeouts=1,
                             rejected=1, remote_stale=1, protocol_errors=1, authentication_failures=1,
                             share_queue_full=1, solver_retries=1, solver_fallbacks=1, solver_fault_mask=2).items():
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                self.validate(session={**self.session, key: val})
        for key in self.session:
            with self.subTest(missing=key), self.assertRaises(RuntimeError):
                self.validate(session={k: v for k, v in self.session.items() if k != key})

    def test_fragmented_login_and_acknowledged_share(self):
        # Exercise real listener acceptance and upstream connection as well as
        # per-frame forwarding; direct socketpair tests alone miss setup bugs.
        listener = socket.socket()
        listener.bind(('127.0.0.1', 0))
        listener.listen(2)
        listener.settimeout(3)
        proxy = FirstConnectionDropProxy(listener.getsockname()[1])
        client = socket.create_connection(('127.0.0.1', proxy.port), timeout=3)
        upstream, _ = listener.accept()
        upstream.settimeout(3)
        try:
            with client.makefile('rb') as client_reader, upstream.makefile('rb') as peer_reader:
                login = json.dumps({'id': 1, 'method': 'login'}).encode() + b'\n'
                client.sendall(login[:5]); client.sendall(login[5:])
                self.assertEqual(peer_reader.readline(), login)
                reply = b'{"id":1,"result":"ok"}\n'
                upstream.sendall(reply[:10]); upstream.sendall(reply[10:])
                self.assertEqual(client_reader.readline(), reply)
                self.assertFalse(proxy.drop_confirmed)
                submit = b'{"id":2,"method":"submit"}\n'
                client.sendall(submit)
                self.assertEqual(peer_reader.readline(), submit)
                self.assertFalse(proxy.drop_confirmed)
                accepted = b'{"id":2,"result":"ok"}\n'
                upstream.sendall(accepted[:7]); upstream.sendall(accepted[7:])
                self.assertEqual(client_reader.readline(), accepted)
                self.assertEqual(client_reader.readline(), b'')
                self.assertTrue(proxy.drop_confirmed)
            # Second connection must forward and stay open after the reply.
            with socket.create_connection(('127.0.0.1', proxy.port), timeout=3) as second:
                peer, _ = listener.accept()
                with peer, second.makefile('rb') as second_reader, peer.makefile('rb') as peer_reader:
                    second.sendall(login)
                    self.assertEqual(peer_reader.readline(), login)
                    peer.sendall(reply)
                    self.assertEqual(second_reader.readline(), reply)
                    second.sendall(submit)
                    self.assertEqual(peer_reader.readline(), submit)
                    peer.sendall(accepted)
                    self.assertEqual(second_reader.readline(), accepted)
                    second.sendall(submit)
                    self.assertEqual(peer_reader.readline(), submit)
                    self.assertEqual(proxy.accepted, 2)
        finally:
            client.close(); upstream.close(); proxy.close(); listener.close()

    def test_fixture_failures(self):
        with self.assertRaises(RuntimeError): self.validate(pool={**self.pool, 'failure': 'fixture failed'})
        with self.assertRaises(RuntimeError): self.validate(drop_confirmed=False)
        with self.assertRaises(RuntimeError): self.validate(wall_seconds=10)
        with self.assertRaises(RuntimeError): self.validate(returncode=7)
        with self.assertRaises(RuntimeError): self.validate(guardian=dict(reason='duration_limit', restarts=1, hangs=0))
        with self.assertRaises(RuntimeError): self.validate(guardian=None)
        duplicate = copy.deepcopy(self.pool)
        duplicate['submits'][1] = {**duplicate['submits'][0], 'connection': 2}
        with self.assertRaises(RuntimeError): self.validate(pool=duplicate)
        one_connection = copy.deepcopy(self.pool)
        one_connection['submits'][1]['connection'] = 1
        with self.assertRaises(RuntimeError): self.validate(pool=one_connection)

    def test_exhaustion_policy(self):
        guardian = dict(event='guardian', action='exit', reason='solver_recovery_failed',
                        solver_recoveries=2, restarts=2, hangs=0, solver_retries=24,
                        solver_fallbacks=24, solver_fault_mask=32)
        terminal = dict(event='solver_health', action='recovery_required',
                        reason='solver_recovery_exhausted')
        stderr = '\n'.join(['not json', '7'] + [json.dumps(e) for e in [terminal] * 3 + [guardian]])
        self.assertEqual(parse_events(stderr), (guardian, [terminal] * 3))
        validate_exhaustion(7, guardian, [terminal] * 3)
        # The superseded policy stopped after one worker without reinitializing.
        superseded = dict(guardian, reason='productive_health_failed', solver_recoveries=0,
                          restarts=0, solver_retries=8, solver_fallbacks=8)
        for args in ((7, superseded, [terminal]), (7, guardian, [terminal] * 2),
                     (7, guardian, [terminal] * 4), (3, guardian, [terminal] * 3),
                     (7, {}, [terminal] * 3), (7, guardian, [terminal] * 3, 'fixture failed')):
            with self.assertRaises(RuntimeError): validate_exhaustion(*args)
        for key, value in dict(reason='restart_limit', solver_recoveries=3, restarts=3, hangs=1,
                               solver_retries=23, solver_fallbacks=23, solver_fault_mask=0).items():
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                validate_exhaustion(7, dict(guardian, **{key: value}), [terminal] * 3)


if __name__ == '__main__':
    unittest.main()
