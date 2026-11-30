"""The server starts, registers at the API and a player can log in and run st1."""

import os
import stat

import dataset
from harness import wait_for

RUN_TIMEOUT = int(os.environ.get('ODFE_E2E_TIMEOUT', '90'))


def test_server_registers_at_the_api(server, api):
    assert server.wait_log(r'registered at .* as server 4242', 20), server.log()[-2000:]
    assert len(api.calls('/register-server')) >= 1
    # the key file is 32 bytes and only readable by the server
    assert server.key_file.stat().st_size == 32
    assert stat.S_IMODE(server.key_file.stat().st_mode) == 0o600


def test_server_keeps_pushing_its_status(server, api):
    assert wait_for(lambda: len(api.calls('/register-server')) >= 3, 20), 'no heartbeat register calls'
    status = api.state()['server_status']
    assert status['map'] == 'st1' and status['port'] == server.port


def test_device_login_and_command(server, api, start_player):
    player = start_player(server, name='rs_login', commands=['0.5:say "!login"', '12:say "!time"'],
                          duration=25, timeout=45)
    code = wait_for(player.login_code, 20)
    assert code, 'the player got no login code:\n' + player.output()[-2000:]
    assert api.calls('/login/start')
    api.confirm_login(code, dataset.LOGIN_USER)
    assert wait_for(lambda: api.calls('/user/touch-login'), 30), 'login/poll did not apply the code'
    assert wait_for(lambda: api.calls('/time'), 30), '!time did not reach the API'


def test_finish_line_submits_exactly_once(server, api, start_player):
    player = start_player(server, name='rs_run', commands=['0.5:say "!login"'], duration=RUN_TIMEOUT,
                          timeout=RUN_TIMEOUT + 30, exit_on='reached the finish line', exit_delay=3)
    code = wait_for(player.login_code, 20)
    assert code, player.output()[-2000:]
    api.confirm_login(code, dataset.LOGIN_USER)
    assert server.wait_log(r'ClientTimerStop:', RUN_TIMEOUT), 'no finish within %ds' % RUN_TIMEOUT
    assert wait_for(lambda: api.calls('/records/submit'), 20), 'no records/submit call'
    assert wait_for(lambda: server.wait_log(r'you are now rank|sets the first time|record', 5), 10)
    submits = api.bodies('/records/submit')
    assert len(submits) == 1
    assert submits[0]['user_id'] == dataset.LOGIN_USER and submits[0]['map'] == 'st1'
