"""Chat commands of a logged in player, answered from the data of the fake API."""

import re

import dataset
from harness import wait_for


def plain(text):
    """The text without Quake 3 colour codes."""
    return re.sub(r'\^[0-9A-Za-z]', '', text)


def df_ms(mstime):
    return '%d:%03d' % (mstime // 1000, mstime % 1000)


def run_ranking(users, records):
    """The st1 vq3 ranking as [(strip name, mstime)] sorted by time."""
    entries = records[(dataset.RUN_MAP, 0, 0)]
    return sorted(((users[uid]['strip'], mstime) for uid, (mstime, _) in entries.items()), key=lambda e: e[1])


def test_info_commands(server, api, start_player):
    users, records = dataset.build(1)
    ranking = run_ranking(users, records)
    # the server drops commands of one player that come less than about two seconds apart
    player = start_player(server, name='rs_cmds', duration=60, timeout=80, commands=[
        '0.5:say "!login"', '4:say "!time"', '3:say "!top"', '3:say "!rank 3"', '3:say "!mapinfo st1"',
        '3:say "!recent"', '3:say "!who"'])
    code = wait_for(player.login_code, 20)
    assert code, player.output()[-2000:]
    api.confirm_login(code, dataset.LOGIN_USER)
    assert wait_for(lambda: 'NO Results' in player.output(), 45), plain(player.output())[-3000:]
    out = plain(player.output())

    assert 'you are now logged in as Tester' in out
    # a player without a time on the map
    assert 'Tester has no time found on st1 for vq3' in out
    # the top list: the names in the order of the dataset, with their times
    top = out[out.index('Rankings on st1'):]
    positions = [top.index(name) for name, _ in ranking]
    assert positions == sorted(positions)
    assert df_ms(ranking[0][1]) in top
    # !rank 3: the player in third place
    name, mstime = ranking[2]
    assert re.search(r'%s is rank 3 of %d with %s' % (name, len(ranking), re.escape(df_ms(mstime))), out), out[-3000:]
    assert 'Map Information for st1' in out and 'Strafe Test 1' in out
    assert 'Recent Maps' in out
    calls = {entry['path'] for entry in api.calls()}
    for endpoint in ('/time', '/top', '/rank/at', '/map/info', '/maps/recent', '/who'):
        assert '/api/ingame' + endpoint in calls, endpoint
