"""The server and the record system when the API is down, slow, refuses or loses answers."""

import os

import dataset
from fakes import FakeApi
from harness import free_port, wait_for

RUN_TIMEOUT = int(os.environ.get('ODFE_E2E_TIMEOUT', '90'))


def test_server_starts_without_the_api_and_registers_later(start_server, tls_cert, tmp_path):
    port = free_port()
    down = type('Down', (), {'url': 'https://localhost:%d/api/ingame' % port, 'cert': tls_cert[0]})()
    server = start_server(fake_api=down)
    assert server.wait_log(r'Server: st1', 30), 'the server must start although the API is down'
    api = FakeApi(tls_cert[0], tls_cert[1], tmp_path, port=port)
    try:
        assert server.wait_log(r'registered at .* as server 4242', 40), server.log()[-2000:]
        assert api.calls('/register-server')
    finally:
        api.stop()


def test_pending_registration_is_completed_after_the_approval(start_server, api_factory):
    api = api_factory(approval='pending')
    server = start_server(fake_api=api)
    assert server.wait_log(r'Server: st1', 30)
    assert wait_for(lambda: api.calls('/register-server'), 20)
    assert not server.wait_log(r'registered at .* as server', 5), 'registered although the approval is pending'
    api.control('approval', {'mode': 'auto'})
    assert server.wait_log(r'registered at .* as server 4242', 30), server.log()[-2000:]


def _run_to_the_finish(server, api, start_player):
    player = start_player(server, name='rs_fail', commands=['0.5:say "!login"'], duration=RUN_TIMEOUT,
                          timeout=RUN_TIMEOUT + 60, exit_on='reached the finish line', exit_delay=3)
    code = wait_for(player.login_code, 20)
    assert code, player.output()[-2000:]
    api.confirm_login(code, dataset.LOGIN_USER)
    return player


def test_a_refused_submit_is_retried_and_delivered_once(server, api, start_player):
    api.control('fault', {'path': '/records/submit', 'count': 2, 'status': 503, 'code': 'unavailable',
                          'retry_after': 1})
    _run_to_the_finish(server, api, start_player)
    assert wait_for(lambda: len(api.state()['submitted']) == 1, RUN_TIMEOUT + 90), \
        'the record was not delivered after the outage:\n' + server.log()[-2000:]
    statuses = [entry['status'] for entry in api.calls('/records/submit')]
    assert statuses.count(503) == 2 and statuses[-1] == 200


def test_a_lost_answer_of_a_submit_is_a_replay(start_server, api_factory, fault_proxy_factory, start_player):
    api = api_factory(tls=False)
    proxy = fault_proxy_factory(api.port)
    proxy.mode('lost', path='records/submit', count=1)
    server = start_server(fake_api=type('ViaProxy', (), {'url': proxy.url, 'cert': api.cert})())
    assert server.wait_log(r'registered at .* as server 4242', 40), server.log()[-2000:]
    _run_to_the_finish(server, api, start_player)
    assert wait_for(lambda: len(api.calls('/records/submit')) >= 2, RUN_TIMEOUT + 90), 'the submit was not retried'
    submits = api.state()['submitted']
    assert len(submits) == 1, 'the replayed submit must not create a second record'
