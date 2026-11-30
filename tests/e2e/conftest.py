"""Fixtures of the end-to-end tests: a real dedicated server, a fake player, the fake API.

The tests start the oDFe dedicated server with the record system against the fake in-game API
(fake_api/fake_api.py) and join it with the headless Quake 3 client of support/q3client.py.

They need game assets that cannot be shipped with the repository. Point these variables to them:

    ODFE_BASEQ3_DIR   a directory with pak0.pk3 ... pak8.pk3 of the base game
    ODFE_DEFRAG_DIR   a directory with the defrag mod pk3s (zz-defrag_vm_191.pk3, zz-defrag_media_191.pk3,
                      zz-defrag_fix_mapscripts_190.pk3, zz-defrag_fix_shaders_190.pk3) and st1.pk3

Without them every e2e test is skipped, which is what happens in CI.

    ODFE_SERVER_BIN   the dedicated server with the record system (default: build it into build/e2e)
    ODFE_E2E_TIMEOUT  seconds a finish line run may take (default 90)
"""

import glob
import os
import re
import subprocess
import sys

import pytest

from harness import REPO_ROOT, TESTS_DIR, free_port, wait_for

BASE_PAKS = ['pak%d.pk3' % i for i in range(9)]
DEFRAG_PK3S = ['zz-defrag_vm_191.pk3', 'zz-defrag_media_191.pk3', 'zz-defrag_fix_mapscripts_190.pk3',
               'zz-defrag_fix_shaders_190.pk3', 'st1.pk3']
Q3CLIENT = os.path.join(TESTS_DIR, 'support', 'q3client.py')
LOGIN_CODE = re.compile(r'\b[2-9A-HJKMNP-Z]{4}-[2-9A-HJKMNP-Z]{4}\b')


def _asset_problem():
    baseq3 = os.environ.get('ODFE_BASEQ3_DIR')
    defrag = os.environ.get('ODFE_DEFRAG_DIR')
    if not baseq3 or not defrag:
        return 'set ODFE_BASEQ3_DIR and ODFE_DEFRAG_DIR to run the e2e tests (see tests/README.md)'
    for directory, names in ((baseq3, BASE_PAKS), (defrag, DEFRAG_PK3S)):
        for name in names:
            if not os.path.isfile(os.path.join(directory, name)):
                return 'missing %s in %s' % (name, directory)
    return None


def pytest_collection_modifyitems(config, items):
    problem = _asset_problem()
    if problem is None:
        return
    skip = pytest.mark.skip(reason=problem)
    for item in items:
        if '/e2e/' in str(item.fspath).replace(os.sep, '/'):
            item.add_marker(skip)


@pytest.fixture(scope='session')
def server_binary():
    explicit = os.environ.get('ODFE_SERVER_BIN')
    if explicit:
        return explicit
    build_dir = os.path.join(REPO_ROOT, 'build', 'e2e')
    subprocess.run(['make', '-j8', 'BUILD_CLIENT=0', 'USE_RECORDSYSTEM=1', 'BUILD_DIR=' + build_dir],
                   cwd=REPO_ROOT, check=True, stdout=subprocess.DEVNULL)
    binaries = [p for p in glob.glob(os.path.join(build_dir, 'release-*', 'oDFe.rs.ded.*'))
                if not p.endswith('.dSYM')]
    assert binaries, 'the build produced no dedicated server in ' + build_dir
    return max(binaries, key=os.path.getmtime)


class GameServer:
    """A dedicated server with the record system on one map, started in its own directory."""

    # the physics of the defrag record run: promode off, fixed pmove, no interference
    PHYSICS = ['df_promode', '0', 'pmove_fixed', '1', 'pmove_msec', '8', 'df_mp_interferenceOff', '3',
               'g_speed', '320', 'g_gravity', '800', 'g_knockback', '1000']

    def __init__(self, binary, work, api, game_map='st1', extra=()):
        self.work = work
        self.port = free_port('udp')
        self.log_path = work / 'server.log'
        self.api = api
        base = work / 'baseq3'
        mod = work / 'defrag'
        (work / 'home').mkdir()
        base.mkdir()
        mod.mkdir()
        for name in BASE_PAKS:
            os.symlink(os.path.join(os.environ['ODFE_BASEQ3_DIR'], name), base / name)
        for name in DEFRAG_PK3S:
            os.symlink(os.path.join(os.environ['ODFE_DEFRAG_DIR'], name), mod / name)
        args = [binary, '+set', 'fs_basepath', str(work), '+set', 'fs_homepath', str(work / 'home'),
                '+set', 'fs_game', 'defrag', '+set', 'net_port', str(self.port), '+set', 'sv_pure', '0',
                '+set', 'sv_maxclients', '4', '+set', 'sv_reconnectlimit', '0', '+set', 'sv_allowDownload', '0',
                '+set', 'rs_data_backend', 'http', '+set', 'rs_api_url', api.url, '+set', 'rs_api_ca', api.cert,
                '+set', 'g_gametype', '0']
        for key, value in zip(self.PHYSICS[::2], self.PHYSICS[1::2]):
            args += ['+set', key, value]
        args += list(extra) + ['+map', game_map]
        self._log = open(self.log_path, 'w')
        self.process = subprocess.Popen(args, stdout=self._log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)

    @property
    def key_file(self):
        return self.work / 'home' / 'defrag' / 'rs_server.key'

    def log(self):
        return self.log_path.read_text(errors='replace')

    def wait_log(self, pattern, timeout=30):
        """The first match of the regex `pattern` in the server log, or None."""
        def look():
            if self.process.poll() is not None:
                return self.log() if re.search(pattern, self.log()) else 'died'
            return re.search(pattern, self.log())
        found = wait_for(look, timeout)
        if found == 'died':
            return None
        return found

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(10)
            except subprocess.TimeoutExpired:
                self.process.kill()
        self._log.close()


class Player:
    """A fake player: support/q3client.py joined to a server, running the given commands."""

    def __init__(self, server, work, name='rs_bot', commands=(), duration=60, timeout=120, exit_on=None,
                 exit_delay=0, yaw=0):
        self.log_path = work / ('client-%s.log' % name)
        args = [sys.executable, '-B', Q3CLIENT, '--host', '127.0.0.1', '--port', str(server.port),
                '--name', name, '--yaw', str(yaw), '--duration', str(duration), '--timeout', str(timeout)]
        for command in commands:
            args += ['--cmd', command]
        if exit_on:
            args += ['--exit-on', exit_on, '--exit-delay', str(exit_delay)]
        self._log = open(self.log_path, 'w')
        self.process = subprocess.Popen(args, stdout=self._log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)

    def output(self):
        return self.log_path.read_text(errors='replace')

    def wait_output(self, pattern, timeout=30):
        return wait_for(lambda: re.search(pattern, self.output()), timeout)

    def login_code(self):
        """The login code the player was shown last, or None."""
        codes = LOGIN_CODE.findall(self.output())
        return codes[-1] if codes else None

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(5)
            except subprocess.TimeoutExpired:
                self.process.kill()
        self._log.close()


@pytest.fixture
def start_server(server_binary, api, tmp_path):
    """start_server(**options) -> a GameServer registered at the default fake API; stopped after the test."""
    started = []

    def start(fake_api=None, **options):
        work = tmp_path / ('server%d' % len(started))
        work.mkdir()
        srv = GameServer(server_binary, work, fake_api or api, **options)
        started.append(srv)
        return srv

    yield start
    for srv in started:
        srv.stop()


@pytest.fixture
def server(start_server):
    """A server on st1 that has registered at the fake API."""
    srv = start_server()
    assert srv.wait_log(r'Server: st1', 30), 'the server did not load st1:\n' + srv.log()[-2000:]
    assert srv.wait_log(r'RecordSystem: initialized \(http backend', 10), srv.log()[-2000:]
    return srv


@pytest.fixture
def start_player(tmp_path):
    started = []

    def start(srv, **options):
        player = Player(srv, tmp_path, **options)
        started.append(player)
        return player

    yield start
    for player in started:
        player.stop()
