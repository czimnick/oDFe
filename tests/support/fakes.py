"""The fake in-game API and the fault proxy as processes the tests can start and control."""

import json
import os
import socket
import ssl
import subprocess
import sys
import urllib.error
import urllib.request

from harness import TESTS_DIR, free_port, wait_for

FAKE_API = os.path.join(TESTS_DIR, 'fake_api', 'fake_api.py')


class FakeApi:
    """A running fake_api.py and its test control interface."""

    def __init__(self, cert, key, tmp_path, approval='auto', heartbeat='2,3', seed=1, validate=True, tls=True,
                 port=None):
        self.cert = cert
        self.port = port or free_port()
        self.scheme = 'https' if tls else 'http'
        self.log_path = tmp_path / ('fake-api-%d.log' % self.port)
        args = [sys.executable, '-B', FAKE_API, '--port', str(self.port), '--approval', approval,
                '--heartbeat', heartbeat, '--seed', str(seed)]
        if tls:
            args += ['--cert', cert, '--key', key]
        if not validate:
            args.append('--no-validate')
        self._log = open(self.log_path, 'w')
        self.process = subprocess.Popen(args, stdout=self._log, stderr=subprocess.STDOUT)
        self._context = ssl.create_default_context(cafile=cert) if tls else None
        if not wait_for(lambda: 'listening' in self.log_path.read_text() or self.process.poll() is not None, 15):
            raise RuntimeError('the fake api did not start')
        if self.process.poll() is not None:
            raise RuntimeError('the fake api died:\n' + self.log_path.read_text())

    @property
    def url(self):
        return '%s://localhost:%d/api/ingame' % (self.scheme, self.port)

    def request(self, method, path, body=None, headers=None):
        """Returns (status, parsed JSON)."""
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request('%s://localhost:%d%s' % (self.scheme, self.port, path), data=data,
                                     method=method, headers=headers or {})
        if data is not None:
            req.add_header('Content-Type', 'application/json')
        try:
            with urllib.request.urlopen(req, timeout=10, context=self._context) as resp:
                return resp.status, json.loads(resp.read() or b'null')
        except urllib.error.HTTPError as err:
            return err.code, json.loads(err.read() or b'null')

    def control(self, path, body=None):
        status, answer = self.request('POST' if body is not None else 'GET', '/_test/' + path, body)
        assert status == 200, (path, status, answer)
        return answer

    def calls(self, endpoint=None):
        """The request log; with `endpoint` (like '/records/submit') only the calls of that endpoint."""
        log = self.control('log')
        if endpoint is None:
            return log
        return [entry for entry in log if entry['path'] == '/api/ingame' + endpoint]

    def bodies(self, endpoint):
        return [json.loads(entry['body']) for entry in self.calls(endpoint) if entry.get('body')]

    def confirm_login(self, code, user_id):
        self.control('confirm', {'code': code.replace('-', ''), 'userid': user_id})

    def state(self):
        return self.control('state')

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(5)
            except subprocess.TimeoutExpired:
                self.process.kill()
        self._log.close()


PROXY = os.path.join(TESTS_DIR, 'fake_api', 'fault_proxy.py')


class FaultProxy:
    """fault_proxy.py in front of a plain http fake API; the game server talks to the proxy."""

    def __init__(self, upstream_port, tmp_path):
        self.port = free_port()
        self.url = 'http://127.0.0.1:%d/api/ingame' % self.port
        self._log = open(tmp_path / 'fault-proxy.log', 'w')
        self.process = subprocess.Popen(
            [sys.executable, '-B', PROXY, '--port', str(self.port), '--upstream', 'http://127.0.0.1:%d' % upstream_port],
            stdout=self._log, stderr=subprocess.STDOUT)
        if not wait_for(lambda: self._reachable(), 10):
            raise RuntimeError('the fault proxy did not start')

    def _reachable(self):
        try:
            socket.create_connection(('127.0.0.1', self.port), 1).close()
            return True
        except OSError:
            return False

    def mode(self, mode, **options):
        """Switch the fault, for example mode('lost', path='records/submit', count=1)."""
        req = urllib.request.Request('http://127.0.0.1:%d/_proxy/mode' % self.port, method='POST',
                                     data=json.dumps(dict(options, mode=mode)).encode(),
                                     headers={'Content-Type': 'application/json'})
        urllib.request.urlopen(req, timeout=5).read()

    def log(self):
        with urllib.request.urlopen('http://127.0.0.1:%d/_proxy/log' % self.port, timeout=5) as resp:
            return json.loads(resp.read())

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            self.process.wait(5)
        self._log.close()
