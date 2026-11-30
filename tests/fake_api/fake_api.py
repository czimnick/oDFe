#!/usr/bin/env python3
"""A fake of the in-game API (docs/ingame-api/openapi.yaml) for the oDFe http backend.

It implements /api/ingame/register-server (Ed25519 signature, nonce, clock
window, pending/approved/rejected, 120 second sliding token) and enough data
endpoints for a record system server to run against it: ping, login start/poll/
cancel, user find/info/touch-login/logout, admin bits, time, rank stats/of-time/
at/ties, top, who, servers, server/status, map find/info/rates, maps/recent,
records/submit (idempotent, with the announcement lines of the spec).  The data
is a seeded synthetic dataset (dataset.py) held in memory.  It is a test double,
not a real server: no persistence, no rate limits, the ranking is the
"1 + strictly lower" rule on a dict.

Every request body and every response is validated against the schemas of
docs/ingame-api/openapi.yaml (PyYAML and jsonschema are required), so a request
the game builds wrongly fails here with a 400 and the answers of the fake can
not drift from the spec.  --no-validate switches that off.

Test control (not part of the API, unauthenticated, for the test script):
    GET  /_test/log                  the request log (method, path, status, body of data calls)
    POST /_test/approval {"mode": "auto|pending|rejected|disabled|reapproval"}
    POST /_test/confirm  {"code": "ABCD1234", "userid": 42}   confirm a login code
    POST /_test/revoke               every session token becomes unknown (the next call is a 401)
    POST /_test/fault    {"path": "/records/submit", "count": 2, "status": 503, "code": "unavailable"}
    POST /_test/skew     {"seconds": 500}  answer the next register call with timestamp_skew
    POST /_test/admin-bits {"userid": 42, "bits": 8191}  set the admin bits of a user
    GET  /_test/state                the data the fake serves: users, records, submitted records, the last server status

Usage: fake_api.py --port 8443 [--cert cert.pem --key key.pem] [--approval auto]
                   [--openapi .../openapi.yaml | --no-validate] [--heartbeat 2,3] [--seed 1]
Requires: python3 with the "cryptography", "PyYAML" and "jsonschema" packages.
"""

import argparse
import base64
import os
import hashlib
import json
import re
import secrets
import ssl
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey

import dataset

DEFAULT_OPENAPI = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'docs', 'ingame-api',
                               'openapi.yaml')

SERVER_ID = 4242
LOGIN_ALPHABET = '23456789ABCDEFGHJKMNPQRSTUVWXYZ'
TOKEN_WINDOW = 120
TOKEN_MAX_AGE = 86400

lock = threading.RLock()


class State:
    def __init__(self, approval, heartbeat, seed=1):
        self.approval = approval
        self.heartbeat = heartbeat
        self.tokens = {}          # token -> expires
        self.token_issued = {}
        self.nonces = set()
        self.log = []
        self.faults = []
        self.skew = 0
        self.key_id = None
        self.next_login_id = 1
        self.logins = {}          # id -> dict
        self.users, self.records = dataset.build(seed)
        self.admin_bits = {}      # user id -> bits
        self.submitted = []       # the records/submit bodies the fake accepted
        self.record_ids = {}      # id -> (request hash, response)
        self.server_status = {}


STATE = None
SPEC = None


class Spec:
    """Request and response schemas of openapi.yaml, when yaml and jsonschema exist."""

    def __init__(self, path):
        import yaml
        import jsonschema
        self.jsonschema = jsonschema
        self.doc = yaml.safe_load(open(path))
        self.ops = {}
        for p, item in self.doc['paths'].items():
            for method, op in item.items():
                if method not in ('get', 'post'):
                    continue
                req = None
                body = op.get('requestBody')
                if body:
                    req = body['content']['application/json']['schema']
                resp = {}
                for status in ('200', '202'):
                    res = op['responses'].get(status)
                    if res and 'content' in res:
                        resp[status] = res['content']['application/json']['schema']
                self.ops[(method.upper(), '/api/ingame' + p)] = (req, resp)

    def check(self, schema, value):
        wrapped = dict(schema)
        wrapped['components'] = self.doc['components']
        self.jsonschema.Draft202012Validator(wrapped).validate(value)


def b64url(raw):
    return base64.urlsafe_b64encode(raw).rstrip(b'=').decode()


def unb64url(text):
    return base64.urlsafe_b64decode(text + '=' * (-len(text) % 4))


def df_time(ms):
    return '%d:%02d.%03d' % (ms // 60000, (ms // 1000) % 60, ms % 1000)


def modeclass(mode):
    return 0 if mode <= 0 else mode


def rank_of(records, mstime):
    return 1 + sum(1 for (t, _) in records.values() if t < mstime)


def error(handler, status, code, text, extra_headers=None):
    handler.respond(status, {'error': {'code': code, 'text': text}}, extra_headers)


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    server_version = 'fake-ingame-api'

    def log_message(self, fmt, *args):
        pass

    def respond(self, status, obj, extra_headers=None):
        raw = json.dumps(obj).encode()
        self.send_response(status)
        self.send_header('Content-Type', 'application/json; charset=utf-8')
        self.send_header('Content-Length', str(len(raw)))
        self.send_header('X-Ingame-Api', '1')
        self.send_header('Cache-Control', 'no-store')
        for k, v in (extra_headers or {}).items():
            self.send_header(k, str(v))
        self.end_headers()
        self.wfile.write(raw)
        self.last_status = status
        self.last_response = obj

    def read_body(self):
        length = int(self.headers.get('Content-Length') or 0)
        return self.rfile.read(length) if length else b''

    def do_GET(self):
        self.handle_request('GET')

    def do_POST(self):
        self.handle_request('POST')

    def handle_request(self, method):
        self.last_status = 0
        self.last_response = None
        raw = self.read_body()
        path = self.path.split('?', 1)[0]
        body_text = raw.decode('utf-8', 'replace')
        try:
            if path.startswith('/_test/'):
                self.control(method, path, raw)
                return
            with lock:
                self.dispatch(method, path, raw)
        except Exception as exc:  # a bug of the fake must be visible in the test
            sys.stderr.write('fake api error: %r\n' % (exc,))
            error(self, 500, 'internal', 'fake api bug')
        finally:
            with lock:
                entry = {'method': method, 'path': path, 'status': self.last_status}
                # no secrets in the log: no register bodies, no tokens, no signatures
                if path != '/api/ingame/register-server':
                    entry['body'] = body_text
                STATE.log.append(entry)

    # ---- test control ----

    def control(self, method, path, raw):
        data = json.loads(raw) if raw else {}
        with lock:
            if path == '/_test/log':
                self.respond(200, STATE.log)
            elif path == '/_test/approval':
                STATE.approval = data['mode']
                self.respond(200, {'ok': True})
            elif path == '/_test/confirm':
                for login in STATE.logins.values():
                    if login['code'] == data['code'] and login['status'] == 0:
                        login['status'] = 1
                        login['user_id'] = int(data['userid'])
                        self.respond(200, {'ok': True})
                        return
                self.respond(404, {'ok': False})
            elif path == '/_test/revoke':
                STATE.tokens.clear()
                self.respond(200, {'ok': True})
            elif path == '/_test/fault':
                STATE.faults.append(dict(data))
                self.respond(200, {'ok': True})
            elif path == '/_test/skew':
                STATE.skew = int(data['seconds'])
                self.respond(200, {'ok': True})
            elif path == '/_test/admin-bits':
                STATE.admin_bits[int(data['userid'])] = int(data['bits'])
                self.respond(200, {'ok': True})
            elif path == '/_test/state':
                self.respond(200, {
                    'users': {str(k): v for k, v in STATE.users.items()},
                    'records': {'%s|%d|%d' % k: {str(u): list(v) for u, v in recs.items()}
                                for k, recs in STATE.records.items()},
                    'submitted': STATE.submitted, 'server_status': STATE.server_status})
            else:
                self.respond(404, {'ok': False})

    # ---- the API ----

    def dispatch(self, method, path, raw):
        if self.headers.get('X-Ingame-Api') != '1':
            return error(self, 400, 'bad_request', 'X-Ingame-Api must be 1')
        if not path.startswith('/api/ingame/'):
            return error(self, 404, 'not_found', 'unknown endpoint')
        endpoint = path[len('/api/ingame'):]

        if path == '/api/ingame/register-server':
            return self.register(raw)

        # bearer calls
        auth = self.headers.get('Authorization', '')
        token = auth[7:] if auth.startswith('Bearer ') else ''
        now = time.time()
        if token not in STATE.tokens:
            return error(self, 401, 'token_unknown', 'unknown token', {'Date': self.date_header()})
        if STATE.tokens[token] < now:
            return error(self, 401, 'token_expired', 'token expired', {'Date': self.date_header()})
        if STATE.approval in ('disabled', 'rejected', 'reapproval'):
            code = 'reapproval_pending' if STATE.approval == 'reapproval' else STATE.approval
            return error(self, 403, code, 'the server may not use the API')

        for i, fault in enumerate(STATE.faults):
            if fault.get('path') == endpoint and fault.get('count', 0) > 0:
                fault['count'] -= 1
                if fault['count'] == 0:
                    del STATE.faults[i]
                return error(self, fault.get('status', 503), fault.get('code', 'unavailable'), 'injected fault',
                             {'Retry-After': fault.get('retry_after', 1)})

        handler = ROUTES.get((method, endpoint))
        if handler is None:
            return error(self, 404, 'not_found', 'unknown endpoint')
        data = {}
        if method == 'POST':
            try:
                data = json.loads(raw)
            except ValueError:
                return error(self, 400, 'bad_request', 'invalid JSON')
            if SPEC is not None:
                schema = SPEC.ops.get((method, path), (None, None))[0]
                if schema is not None:
                    try:
                        SPEC.check(schema, data)
                    except Exception as exc:
                        return error(self, 400, 'bad_request', 'schema: %s' % str(exc).split('\n')[0][:200])
        try:
            result = handler(self, data)
        except Handled:
            return
        if SPEC is not None:
            schema = SPEC.ops.get((method, path), (None, {}))[1].get('200')
            if schema is not None:
                SPEC.check(schema, result)
        self.respond(200, result)

    def date_header(self):
        return time.strftime('%a, %d %b %Y %H:%M:%S GMT', time.gmtime(time.time() + 0))

    def register(self, raw):
        key_id = self.headers.get('X-Server-Key-Id', '')
        timestamp = self.headers.get('X-Timestamp', '')
        signature = self.headers.get('X-Signature', '')
        if not re.fullmatch(r'[0-9a-f]{64}', key_id) or not re.fullmatch(r'[0-9]{10}', timestamp) \
                or not re.fullmatch(r'[0-9a-f]{128}', signature):
            return error(self, 400, 'bad_request', 'bad register headers')
        if STATE.skew:
            skew, STATE.skew = STATE.skew, 0
            return error(self, 401, 'timestamp_skew', 'clock skew %d' % skew, {'Date': self.date_header()})
        if abs(int(timestamp) - time.time()) > 60:
            return error(self, 401, 'timestamp_skew', 'clock', {'Date': self.date_header()})
        try:
            body = json.loads(raw)
        except ValueError:
            return error(self, 400, 'bad_request', 'invalid JSON')
        if SPEC is not None:
            SPEC.check(SPEC.ops[('POST', '/api/ingame/register-server')][0], body)
        public_key = unb64url(body['public_key'])
        if hashlib.sha256(public_key).hexdigest() != key_id:
            return error(self, 401, 'bad_signature', 'key id does not match the public key')
        canonical = '\n'.join(['Q3DF-INGAME-V1', 'POST', self.path.split('?', 1)[0], timestamp, key_id,
                               hashlib.sha256(raw).hexdigest()])
        try:
            Ed25519PublicKey.from_public_bytes(public_key).verify(bytes.fromhex(signature), canonical.encode())
        except InvalidSignature:
            return error(self, 401, 'bad_signature', 'signature check failed')
        nonce = (key_id, body['nonce'])
        if nonce in STATE.nonces:
            return error(self, 401, 'replayed', 'nonce used before')
        STATE.nonces.add(nonce)
        STATE.key_id = key_id
        fingerprint = key_id[:8]

        if STATE.approval == 'rejected' or STATE.approval == 'disabled':
            return error(self, 403, STATE.approval, 'refused')
        if STATE.approval in ('pending', 'reapproval'):
            status = 'pending' if STATE.approval == 'pending' else 'reapproval_pending'
            self.respond_checked(202, {'status': status, 'fingerprint': fingerprint, 'retry_after': 2,
                                       'server_time': int(time.time())})
            return
        STATE.server_status = body
        now = time.time()
        # a token that is still valid is reused (spec 3.7), a new one when it is gone or too old
        token = None
        for tok, exp in STATE.tokens.items():
            if exp >= now and now - STATE.token_issued.get(tok, 0) < TOKEN_MAX_AGE - TOKEN_WINDOW:
                token = tok
        if token is None:
            token = 'q3i1_' + b64url(secrets.token_bytes(32))
            STATE.token_issued[token] = now
        STATE.tokens[token] = now + TOKEN_WINDOW
        hb_min, hb_max = STATE.heartbeat
        self.respond_checked(200, {
            'status': 'approved', 'server_id': SERVER_ID,
            'server_uuid': '%s-%s-%s-%s-%s' % (key_id[0:8], key_id[8:12], key_id[12:16], key_id[16:20], key_id[20:32]),
            'fingerprint': fingerprint, 'token': token, 'token_expires_in': TOKEN_WINDOW,
            'heartbeat_min': hb_min, 'heartbeat_max': hb_max, 'server_time': int(now)})

    def respond_checked(self, status, obj):
        if SPEC is not None:
            SPEC.check(SPEC.ops[('POST', '/api/ingame/register-server')][1][str(status)], obj)
        self.respond(status, obj)


# ---- the data endpoints ----------------------------------------------------------------

def user_row(uid):
    user = STATE.users[uid]
    return {'id': uid, 'visname': user['visname'], 'strip_visname': user['strip']}


def ruleset(data):
    return (data['map'].lower(), data['physic'], modeclass(data['mode']))


def r_ping(h, data):
    return {'api': 1, 'backend': 'fake in-game api 1', 'time': int(time.time())}


def r_login_start(h, data):
    login_id = STATE.next_login_id
    STATE.next_login_id += 1
    code = ''.join(secrets.choice(LOGIN_ALPHABET) for _ in range(8))
    for login in STATE.logins.values():
        if login['client_num'] == data['client_num'] and login['status'] in (0, 1):
            login['status'] = 3
    STATE.logins[login_id] = {'code': code, 'status': 0, 'client_num': data['client_num'], 'user_id': None,
                              'consumed': None}
    return {'id': login_id, 'code': code, 'expires_in': 600}


def r_login_poll(h, data):
    rows = []
    for login_id in data['ids']:
        login = STATE.logins.get(login_id)
        if login is None:
            rows.append({'id': login_id, 'kind': 'expired'})
        elif login['status'] == 1:
            login['status'] = 2
            login['consumed'] = time.time()
            rows.append({'id': login_id, 'kind': 'applied', 'userid': login['user_id'],
                         'visname': STATE.users[login['user_id']]['visname']})
        elif login['status'] == 2 and time.time() - login['consumed'] < 60:
            rows.append({'id': login_id, 'kind': 'applied', 'userid': login['user_id'],
                         'visname': STATE.users[login['user_id']]['visname']})
        elif login['status'] in (2, 3):
            rows.append({'id': login_id, 'kind': 'expired'})
    return {'rows': rows}


def r_login_cancel(h, data):
    login = STATE.logins.get(data['id'])
    if login and login['status'] in (0, 1):
        login['status'] = 3
    return {'ok': True}


def r_ok(h, data):
    return {'ok': True}


def r_user_find(h, data):
    query = data['query'].lower()
    if data.get('by_id'):
        matches = [user_row(u) for u in STATE.users if str(u) == query]
    else:
        exact = [u for u, v in STATE.users.items() if v['strip'].lower() == query]
        prefix = [u for u, v in STATE.users.items() if v['strip'].lower().startswith(query)]
        sub = [u for u, v in STATE.users.items() if query in v['strip'].lower()]
        pick = exact if len(exact) == 1 else prefix if len(prefix) == 1 else sub
        matches = [user_row(u) for u in sorted(pick)[:10]]
    return {'matches': matches}


def r_user_info(h, data):
    user = STATE.users.get(data['user_id'])
    if user is None:
        return {'found': False, 'visname': '', 'country': '', 'total': 0}
    total = sum(1 for recs in STATE.records.values() if data['user_id'] in recs)
    return {'found': True, 'visname': user['visname'], 'country': user['country'], 'total': total}


def r_admin_bits(h, data):
    return {'bits': STATE.admin_bits.get(data['user_id'], 0)}


def pos(records, uid):
    if uid not in records:
        return {'found': False, 'mstime': 0, 'dfrank': 0, 'count': len(records),
                'record': min((t for t, _ in records.values()), default=0), 'timestamp': 0}
    mstime, ts = records[uid]
    return {'found': True, 'mstime': mstime, 'dfrank': rank_of(records, mstime), 'count': len(records),
            'record': min(t for t, _ in records.values()), 'timestamp': ts}


def r_time(h, data):
    return pos(STATE.records.get(ruleset(data), {}), data['user_id'])


def r_rank_stats(h, data):
    records = STATE.records.get(ruleset(data), {})
    return {'count': len(records), 'record': min((t for t, _ in records.values()), default=0)}


def r_rank_of_time(h, data):
    return {'rank': rank_of(STATE.records.get(ruleset(data), {}), data['mstime'])}


def r_rank_at(h, data):
    records = STATE.records.get(ruleset(data), {})
    ordered = sorted(records.items(), key=lambda kv: kv[1][0])
    if not ordered:
        return {'found': False, 'mstime': 0, 'dfrank': 0, 'count': 0, 'record': 0, 'timestamp': 0}
    best = None
    for uid, (t, ts) in ordered:
        if rank_of(records, t) <= data['rank']:
            best = (uid, t, ts)
    if best is None:
        best = (ordered[0][0], ordered[0][1][0], ordered[0][1][1])
    return {'found': True, 'mstime': best[1], 'dfrank': rank_of(records, best[1]), 'count': len(records),
            'record': ordered[0][1][0], 'timestamp': best[2]}


def r_rank_ties(h, data):
    records = STATE.records.get(ruleset(data), {})
    return {'visnames': [STATE.users[u]['visname'] for u, (t, _) in sorted(records.items(), key=lambda kv: kv[1][1])
                         if t == data['mstime']][:64]}


def r_top(h, data):
    records = STATE.records.get(ruleset(data), {})
    ordered = sorted(records.items(), key=lambda kv: kv[1][0])[data.get('startat', 0):data['limit'] + data.get('startat', 0)]
    rows = []
    for uid, (t, ts) in ordered:
        user = STATE.users[uid]
        rows.append({'mstime': t, 'dfrank': rank_of(records, t), 'userid': uid, 'timestamp': ts,
                     'defrag_version': 19108, 'visname': user['visname'], 'strip_visname': user['strip'],
                     'country': user['country']})
    return {'rows': rows}


def r_who(h, data):
    return {'rows': []}


def r_servers(h, data):
    status = STATE.server_status
    if not status:
        return {'servers': []}
    return {'servers': [{'server_id': SERVER_ID, 'name': status['name'], 'map': status['map'],
                         'address': '127.0.0.1:%d' % status['port'], 'players': len(status['players'])}]}


def r_server_status(h, data):
    status = STATE.server_status
    if data['server_id'] != SERVER_ID or not status:
        return {'found': False, 'name': '', 'map': '', 'address': '', 'cur_players': 0, 'speedaward': 0,
                'speedaward_name': '', 'players': []}
    return {'found': True, 'name': status['name'], 'map': status['map'], 'address': '127.0.0.1',
            'cur_players': len(status['players']), 'speedaward': 0, 'speedaward_name': '',
            'players': [{'name': p['name'], 'logged_in': p['uid'] > 0, 'spectator': False, 'mstime': p['mstime']}
                        for p in status['players']]}


def r_map_find(h, data):
    maps = sorted({k[0] for k, v in STATE.records.items() if v and data['term'].lower() in k[0]})
    rows = [{'map': m, 'records': sum(len(v) for k, v in STATE.records.items() if k[0] == m)} for m in maps]
    return {'total': len(rows), 'rows': rows[:12]}


def r_map_info(h, data):
    if data['map'].lower() != 'st1':
        return {'found': False, 'name': '', 'longname': '', 'author': '', 'weapons': 0, 'items': 0, 'funcs': 0,
                'created': ''}
    return {'found': True, 'name': 'st1', 'longname': 'Strafe Test 1', 'author': 'fake', 'weapons': 0, 'items': 0,
            'funcs': 0, 'created': '2020-01-01 00:00:00'}


def r_map_rates(h, data):
    return {'found': data['map'].lower() == 'st1', 'ratecount': '0', 'rateavg': '0', 'skillcount': '0',
            'skillavg': '0'}


def r_maps_recent(h, data):
    return {'rows': [{'name': 'st1', 'longname': 'Strafe Test 1', 'author': 'fake'}]}


def sanitize(text):
    return re.sub(r'[\x00-\x1f]', '', text.replace('"', "'"))[:900]


def r_submit(h, data):
    request_hash = hashlib.sha256(json.dumps({k: v for k, v in data.items() if k not in ('id', 'client_num')},
                                             sort_keys=True).encode()).hexdigest()
    stored = STATE.record_ids.get(data['id'])
    if stored:
        if stored[0] != request_hash:
            h.respond(409, {'error': {'code': 'id_conflict', 'text': 'id used with another record'}})
            raise Handled()
        replay = dict(stored[1])
        replay['replayed'] = True
        return replay
    if data['mstime'] <= 0:
        resp = {'result': 'skipped', 'reason': 'invalid_time', 'rank': None, 'count': None, 'announcements': [],
                'replayed': False}
    else:
        key = (data['map'].lower(), data['physic'], modeclass(data['mode']))
        records = STATE.records.setdefault(key, {})
        before = min((t for t, _ in records.values()), default=None)
        own = records.get(data['user_id'])
        if own is not None and data['mstime'] >= own[0]:
            resp = {'result': 'skipped', 'reason': 'not_faster', 'rank': None, 'count': None, 'announcements': [],
                    'replayed': False}
        else:
            ts = int(time.time()) - data.get('age_seconds', 0)
            records[data['user_id']] = (data['mstime'], ts)
            rank = rank_of(records, data['mstime'])
            visname = STATE.users.get(data['user_id'], {'visname': data['name']})['visname']
            nick = data['name']
            if before is None:
                line = '%s^7 (%s^7) sets the first time with %s' % (nick, visname, df_time(data['mstime']))
            elif rank == 1 and data['mstime'] < before:
                line = '%s^7 (%s^7) broke the server record with %s [-%s]' % (
                    nick, visname, df_time(data['mstime']), df_time(before - data['mstime']))
            elif rank == 1:
                line = '%s^7 (%s^7) equalled the server record with %s' % (nick, visname, df_time(data['mstime']))
            else:
                line = '%s^7 (%s^7) you are now rank %d of %d with %s [+%s]' % (
                    nick, visname, rank, len(records), df_time(data['mstime']), df_time(data['mstime'] - before))
            resp = {'result': 'created' if own is None else 'improved', 'rank': rank, 'count': len(records),
                    'announcements': [sanitize(line)], 'replayed': False}
    STATE.record_ids[data['id']] = (request_hash, resp)
    STATE.submitted.append(data)
    return resp


class Handled(Exception):
    pass


ROUTES = {
    ('GET', '/ping'): r_ping,
    ('POST', '/login/start'): r_login_start,
    ('POST', '/login/poll'): r_login_poll,
    ('POST', '/login/cancel'): r_login_cancel,
    ('POST', '/user/touch-login'): r_ok,
    ('POST', '/user/logout'): r_ok,
    ('POST', '/user/find'): r_user_find,
    ('POST', '/user/info'): r_user_info,
    ('POST', '/admin/bits'): r_admin_bits,
    ('POST', '/admin/log'): r_ok,
    ('POST', '/time'): r_time,
    ('POST', '/rank/stats'): r_rank_stats,
    ('POST', '/rank/of-time'): r_rank_of_time,
    ('POST', '/rank/at'): r_rank_at,
    ('POST', '/rank/ties'): r_rank_ties,
    ('POST', '/top'): r_top,
    ('POST', '/who'): r_who,
    ('GET', '/servers'): r_servers,
    ('POST', '/server/status'): r_server_status,
    ('POST', '/map/find'): r_map_find,
    ('POST', '/map/info'): r_map_info,
    ('POST', '/map/rates'): r_map_rates,
    ('POST', '/maps/recent'): r_maps_recent,
    ('POST', '/records/submit'): r_submit,
}


def main():
    global STATE, SPEC
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--port', type=int, required=True)
    parser.add_argument('--cert')
    parser.add_argument('--key')
    parser.add_argument('--approval', default='auto', choices=['auto', 'pending', 'rejected', 'disabled'])
    parser.add_argument('--heartbeat', default='2,3', help='heartbeat_min,heartbeat_max sent to the game')
    parser.add_argument('--openapi', default=DEFAULT_OPENAPI,
                        help='openapi.yaml every request and response is validated against (default: the one of this repository)')
    parser.add_argument('--no-validate', action='store_true', help='do not validate against the OpenAPI spec')
    parser.add_argument('--seed', type=int, default=1, help='seed of the synthetic dataset')
    args = parser.parse_args()

    hb = tuple(int(x) for x in args.heartbeat.split(','))
    STATE = State(args.approval, hb, args.seed)
    if not args.no_validate:
        SPEC = Spec(args.openapi)
        sys.stderr.write('fake api: validating against %s\n' % os.path.normpath(args.openapi))

    httpd = ThreadingHTTPServer(('127.0.0.1', args.port), Handler)
    httpd.daemon_threads = True
    if args.cert:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(args.cert, args.key)
        httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
    sys.stderr.write('fake api: listening on 127.0.0.1:%d (%s)\n' % (args.port, 'https' if args.cert else 'http'))
    sys.stderr.flush()
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    main()
