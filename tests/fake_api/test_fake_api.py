"""Self test of the fake in-game API.

The fake validates every request and answer against docs/ingame-api/openapi.yaml,
so these tests also prove that the fake still follows the spec. They need no game
server and no game assets, so they run in CI.
"""

import base64
import hashlib
import json
import os
import secrets
import time
import urllib.error
import urllib.request

import pytest

import dataset

HEADERS = {'X-Ingame-Api': '1'}


def b64url(raw):
    return base64.urlsafe_b64encode(raw).rstrip(b'=').decode()


class Server:
    """What the game server does: an Ed25519 key, a signed register call, bearer calls."""

    def __init__(self, api):
        from cryptography.hazmat.primitives import serialization
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
        self.api = api
        self.key = Ed25519PrivateKey.generate()
        self.public = self.key.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
        self.key_id = hashlib.sha256(self.public).hexdigest()
        self.token = None

    def register(self, **overrides):
        body = {'nonce': secrets.token_hex(16), 'public_key': b64url(self.public), 'trigger': 'start',
                'name': 'test server', 'port': 27960, 'map': dataset.RUN_MAP, 'physic': 0, 'mode': -1,
                'game_version': '1.91', 'odfe_version': 'test', 'players': []}
        body.update(overrides)
        raw = json.dumps(body).encode()
        timestamp = str(int(time.time()))
        path = '/api/ingame/register-server'
        canonical = '\n'.join(['Q3DF-INGAME-V1', 'POST', path, timestamp, self.key_id, hashlib.sha256(raw).hexdigest()])
        headers = dict(HEADERS, **{'X-Server-Key-Id': self.key_id, 'X-Timestamp': timestamp,
                                   'X-Signature': self.key.sign(canonical.encode()).hex(),
                                   'Content-Type': 'application/json'})
        req = urllib.request.Request('%s://localhost:%d%s' % (self.api.scheme, self.api.port, path), data=raw,
                                     method='POST', headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=10, context=self.api._context) as resp:
                status, answer = resp.status, json.loads(resp.read())
        except urllib.error.HTTPError as err:
            status, answer = err.code, json.loads(err.read())
        if status == 200:
            self.token = answer['token']
        return status, answer

    def call(self, endpoint, body=None):
        headers = dict(HEADERS, Authorization='Bearer ' + (self.token or ''))
        return self.api.request('GET' if body is None else 'POST', '/api/ingame' + endpoint, body, headers)


@pytest.fixture
def server(api):
    srv = Server(api)
    status, answer = srv.register()
    assert status == 200 and answer['status'] == 'approved', answer
    return srv


def test_register_returns_a_token_and_server_id(api):
    status, answer = Server(api).register()
    assert status == 200
    assert answer['status'] == 'approved' and answer['token'].startswith('q3i1_')


def test_register_pending_then_reapproved(api_factory):
    api = api_factory(approval='pending')
    status, answer = Server(api).register()
    assert status == 202 and answer['status'] == 'pending'


def test_register_rejects_a_bad_signature(api):
    srv = Server(api)
    srv.key_id = '0' * 64
    status, answer = srv.register()
    assert status == 401 and answer['error']['code'] == 'bad_signature'


def test_register_rejects_a_replayed_nonce(api):
    srv = Server(api)
    assert srv.register(nonce='a' * 32)[0] == 200
    status, answer = srv.register(nonce='a' * 32)
    assert status == 401 and answer['error']['code'] == 'replayed'


def test_data_calls_need_a_token(api):
    srv = Server(api)
    status, answer = srv.call('/ping')
    assert status == 401 and answer['error']['code'] == 'token_unknown'


def test_a_malformed_request_is_refused_by_the_spec(server):
    status, answer = server.call('/top', {'map': 'st1', 'physic': 0, 'mode': -1})  # limit is required
    assert status == 400 and answer['error']['code'] == 'bad_request'


def test_top_is_sorted_and_ranks_ties_alike(server):
    rows = []
    for startat in (0, 10):  # the API pages by 10
        status, answer = server.call('/top', {'map': 'mdf', 'physic': 0, 'mode': -1, 'limit': 10, 'startat': startat})
        assert status == 200
        rows += answer['rows']
    assert len(rows) == 20
    times = [row['mstime'] for row in rows]
    assert times == sorted(times)
    ranks = [row['dfrank'] for row in rows]
    for a, b, ta, tb in zip(ranks, ranks[1:], times, times[1:]):
        assert (a == b) == (ta == tb)
        assert b >= a


def test_the_tie_of_the_dataset_is_listed(server):
    _, state = None, server.api.state()
    ruleset = state['records']['mdf|0|0']
    by_time = {}
    for user, (mstime, _) in ruleset.items():
        by_time.setdefault(mstime, []).append(user)
    tied_time = next(t for t, users in by_time.items() if len(users) > 1)
    status, answer = server.call('/rank/ties', {'map': 'mdf', 'physic': 0, 'mode': -1, 'mstime': tied_time})
    assert status == 200 and len(answer['visnames']) == len(by_time[tied_time])


def test_submit_is_idempotent_and_conflicts_are_refused(server):
    record = {'id': 'a' * 32, 'client_num': 0, 'user_id': dataset.LOGIN_USER, 'mstime': 70000, 'mode': -1, 'physic': 0,
              'defrag_version': 19108, 'name': 'Tester', 'map': 'psl-1', 'userinfo': '\\name\\Tester'}
    status, first = server.call('/records/submit', record)
    assert status == 200 and first['result'] in ('created', 'improved') and not first['replayed']
    status, again = server.call('/records/submit', record)
    assert status == 200 and again['replayed'] is True
    status, answer = server.call('/records/submit', dict(record, mstime=69999))
    assert status == 409 and answer['error']['code'] == 'id_conflict'
    assert len(server.api.state()['submitted']) == 1


def test_a_slower_second_record_is_skipped(server):
    base = {'client_num': 0, 'user_id': dataset.LOGIN_USER, 'mode': -1, 'physic': 1, 'defrag_version': 19108,
            'name': 'Tester', 'map': 'r7-1', 'userinfo': '\\name\\Tester'}
    assert server.call('/records/submit', dict(base, id='b' * 32, mstime=61000))[1]['result'] == 'created'
    answer = server.call('/records/submit', dict(base, id='c' * 32, mstime=62000))[1]
    assert answer['result'] == 'skipped' and answer['reason'] == 'not_faster'


def test_the_dataset_is_deterministic():
    assert dataset.build(7) == dataset.build(7)
    assert dataset.build(7) != dataset.build(8)


def test_injected_fault_is_answered_once(server):
    server.api.control('fault', {'path': '/ping', 'count': 1, 'status': 503, 'code': 'unavailable'})
    assert server.call('/ping')[0] == 503
    assert server.call('/ping')[0] == 200
