# Record system tests

The record system talks to an in-game API that is specified in
[docs/ingame-api/openapi.yaml](../docs/ingame-api/openapi.yaml). The tests know nothing but that
contract: they run against a fake API that implements it.

| layer | what it checks | needs | time |
|---|---|---|---|
| `unit/` | pure helpers, the http session, every `RS_Data*` function with canned answers, hostile answers | a C compiler, libcurl headers | seconds |
| `fake_api/` | the fake API itself: signed registration, tokens, rank rules, idempotent submit; every request and answer is validated against the OpenAPI spec | python | seconds |
| `e2e/` | a real dedicated server and a fake player: registration, device login, chat commands, a finish line run that is submitted exactly once, outages and lost answers | python, game assets | minutes |

```sh
tests/run.sh unit    # C unit suites
tests/run.sh fake    # fake API self test
tests/run.sh e2e     # end-to-end (skipped without assets)
tests/run.sh         # all of it
```

The python tests live in `tests/.venv`, created from `requirements.txt` on the first run.
`RS_UNIT_SANITIZE=1 tests/run.sh unit` builds the unit suites with AddressSanitizer and UBSan.

## The fake API (`fake_api/`)

`fake_api.py` serves the API over https with a self signed certificate (the server verifies it through
`rs_api_ca`) or over plain http. Its data is a seeded synthetic dataset (`dataset.py`): invented players,
maps, countries and times, the same for the same seed, so a test computes the answer it expects from the same
function the fake uses. Request and answer shapes are validated against `docs/ingame-api/openapi.yaml`
(`--no-validate` switches that off). A test controls the fake through `/_test/*` (approval mode, login
confirmation, injected faults, admin bits, the data it serves).

`fault_proxy.py` sits between the game server and a plain http fake and refuses, delays, truncates or drops
answers.

The fake implements the operations the e2e tests need: registration, login, `time`, `top`, `rank/*`,
`records/submit`, `who`, `servers`, `map/*` and `maps/recent`. The rest of the spec is covered by the
unit tests with canned answers.

## End-to-end tests (`e2e/`)

They start the dedicated server with the record system against the fake API and join it with
`support/q3client.py`, a headless Quake 3 client written for these tests. Game assets are not part of the
repository. Point these variables to them, otherwise every e2e test is skipped (this is what happens in CI):

| variable | meaning |
|---|---|
| `ODFE_BASEQ3_DIR` | directory with `pak0.pk3` ... `pak8.pk3` of the base game |
| `ODFE_DEFRAG_DIR` | directory with the defrag mod pk3s (`zz-defrag_vm_191.pk3`, `zz-defrag_media_191.pk3`, `zz-defrag_fix_mapscripts_190.pk3`, `zz-defrag_fix_shaders_190.pk3`) and `st1.pk3` |
| `ODFE_SERVER_BIN` | the dedicated server with the record system; default: built into `build/e2e` |
| `ODFE_E2E_TIMEOUT` | seconds a finish line run may take (default 90) |

Notes for writing tests:

* the server drops chat commands of one player that come less than about two seconds apart, so
  space the `--cmd` delays of the fake player by 3 seconds;
* the delay of a `--cmd` is counted from the previous command;
* a finish line run on `st1` takes about 20 seconds.
