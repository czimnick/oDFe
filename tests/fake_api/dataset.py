"""Deterministic synthetic data for the fake in-game API.

Everything here is invented: player names, ids, countries and times come from a
seeded random generator, so a test can compute the answer it expects from the
same dataset the fake serves. Nothing in this module is derived from a real
service.

A dataset is a pair (users, records):

    users    {user_id: {'visname': str, 'strip': str, 'country': str}}
    records  {(map, physic, modeclass): {user_id: (mstime, unix_timestamp)}}

`physic` is 0 (vq3) or 1 (cpm). `modeclass` is 0 for a plain run and 1..7 for a
CTF mode, the same grouping the API uses for a ruleset.
"""

import random

# The test server loads this map: it is the one the e2e finish line run uses.
RUN_MAP = 'st1'

# Fixed players the tests refer to by id.
LOGIN_USER = 42          # confirms the device login of the fake player
ADMIN_USER = 7           # gets admin bits in the tests that ask for them

MAPS = [RUN_MAP, 'mdf', 'cpm22', 'r7-1', 'dfwc2019-1', 'psl-1']

_COUNTRIES = ['DE', 'AT', 'PL', 'NL', 'SE', 'FR', 'RU', 'US', 'CZ', 'DK']
_NAME_PARTS = ['alpha', 'beta', 'gamma', 'delta', 'omega', 'sigma', 'kappa', 'zeta']

BASE_TIMESTAMP = 1_700_000_000
GENERATED_FIRST_ID = 100


def _name(index):
    base = _NAME_PARTS[index % len(_NAME_PARTS)]
    suffix = '' if index < len(_NAME_PARTS) else str(index // len(_NAME_PARTS) + 1)
    return base + suffix


def build(seed=1, players=40):
    """Return (users, records) for `seed`."""
    rng = random.Random(seed)

    users = {
        LOGIN_USER: {'visname': '^2Tester', 'strip': 'Tester', 'country': 'DE'},
        ADMIN_USER: {'visname': '^1Alice', 'strip': 'Alice', 'country': 'AT'},
        8: {'visname': 'Bob', 'strip': 'Bob', 'country': 'PL'},
    }
    for index in range(players):
        name = _name(index)
        colour = '^%d' % (1 + index % 7)
        users[GENERATED_FIRST_ID + index] = {
            'visname': colour + name,
            'strip': name,
            'country': _COUNTRIES[index % len(_COUNTRIES)],
        }

    records = {}
    for map_index, name in enumerate(MAPS):
        for physic in (0, 1):
            for modeclass in (0, 1):
                ruleset = (name, physic, modeclass)
                entries = {}
                if name == RUN_MAP and modeclass == 0:
                    # Very fast times: a real run is always slower, so the game
                    # announces "you are now rank N of M", never a server record.
                    times = sorted(rng.sample(range(3000, 5000), 6))
                    holders = [8, ADMIN_USER] + [GENERATED_FIRST_ID + i for i in range(4)]
                    for holder, mstime in zip(holders, times):
                        entries[holder] = (mstime, BASE_TIMESTAMP + rng.randrange(0, 10_000_000))
                else:
                    base = 40_000 + map_index * 7_000 + physic * 3_000 + modeclass * 1_000
                    count = rng.randrange(12, players)
                    holders = rng.sample(range(GENERATED_FIRST_ID, GENERATED_FIRST_ID + players), count)
                    for holder in holders:
                        entries[holder] = (base + rng.randrange(0, 25_000),
                                           BASE_TIMESTAMP + rng.randrange(0, 10_000_000))
                    # one deterministic tie for the tie-list tests
                    if len(holders) >= 2:
                        first, second = holders[0], holders[1]
                        entries[second] = (entries[first][0], entries[second][1])
                records[ruleset] = entries
    return users, records
