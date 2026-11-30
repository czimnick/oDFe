# Record system: the HTTP backend

The record system reaches its data (users, records, ranks, maps, servers, device
login) through the data layer `code/recordsystem/rs_data.h`. A backend implements that
layer; the cvar `rs_data_backend` chooses it at start:

| value | what |
|---|---|
| `http` (default) | JSON over HTTPS to the in-game API (q3df.org is the reference deployment) |
| `null` | no data: every call answers "unavailable", the record system stays inactive, the server runs as usual |

The `http` backend, in short:

| | `http` |
|---|---|
| what | JSON over HTTPS to the in-game API (q3df.org is the reference deployment) |
| secrets on the game server | none: only an Ed25519 key file |
| server id | assigned by the API server at registration |
| needs | libcurl |
| spec | [ingame-api/openapi.yaml](ingame-api/openapi.yaml) |

## Choosing the backend

```
set rs_data_backend http      // or null; latched: takes effect at the next start
set rs_api_url https://q3df.org/api/ingame
set rs_api_ca ""              // CA bundle (PEM) that verifies the API; empty = the library default
```

* `rs_data_backend` is read once at start. An unknown name is reported on the console and the
  default `http` is used.
* `rs_api_url` must be `https://`. Plain `http://` is accepted for `localhost`,
  `127.0.0.1` and `[::1]` only (development, tests), with a warning. A URL with
  credentials, a query or a space is refused. TLS verification is always on
  (TLS 1.2 or newer); there are no redirects and no proxy.
* `rs_db_threads` is the number of worker threads of the data layer.

## The server key and the approval flow

1. On the first start the server creates `<fs_homepath>/defrag/rs_server.key`: 32
   random bytes (Ed25519 seed) from the OS random source, mode 0600, created
   exclusively (an existing file is never replaced; a file of the wrong size is an
   error). The key never goes into a cvar, a log, a demo or a chat line; the
   server prints a warning when the file is readable by other users.
2. The console shows the **key fingerprint** (first 8 hex characters of the SHA-256
   of the public key, e.g. `56475aa7`) at start and while the registration is
   pending. It is the proof for the operator of the API server that a pending entry is really
   this server (name, address and port in the entry are claims).
3. The server calls `POST /register-server` (signed with the key) at start, at every
   map change (at most once per 5 s) and as heartbeat every 30 to 60 s (random
   jitter, the range is retuned by the answer of the API server). The call carries the
   status of the server (name, map, players) for the server list of the API server.
4. The API server answers:
   * **approved**: token (valid 120 s, renewed by every heartbeat, at most 24 h
     old, then the API server mints a new one) and the server id. All data calls use
     the token. A 401 makes the server register again and repeat the call once.
   * **pending** (202): an admin of the API server has to approve the key. The server tries again
     after `retry_after` seconds and prints the fingerprint once. At most 10 keys
     can wait; if the queue is full the answer is 503 `queue_full` and the server
     retries with backoff.
   * **reapproval pending**: the server appeared from another IP address, the
     approval is revoked until an admin approves again.
   * **rejected / disabled** (403): the server stops calling the API and tries
     one register call every 5 minutes.
5. A lost key file means a new key and a new pending registration: the admin
   approves it as a new server or as "replaces server X".

`rs_status` shows the backend, the state (`registered as server N, token age ..`,
`pending approval`, `denied (code)`), the fingerprint, the next register call, the
number of API calls and failures, the circuit breaker (`api: down for N s`) and
the record queue (`queued, dropped, delivered, rejected, retries`). `rs_dbtest`
pings `GET /ping`.

## Records

A finished run is queued in the bounded in-memory queue (256 records, lost on
restart) with a 128 bit id and delivered one at a time with `POST /records/submit`.
The API server stores the record and answers with the announcement lines (rank, new
record, improvement); the server says them to the players (cut to the 127 bytes of rs_say).
Retries: backoff 5 s doubling to 5 min with jitter; connection errors and timeouts
retry without a limit, 429 and 5xx answers at most 10 attempts, every other answer
(400, 403, 409) drops the record (`rejected` in `rs_status`). The id makes a retry
after a lost answer harmless (the API server returns the stored answer, flagged
`replayed`). `age_seconds` tells the API server how long the record waited.

## Failure behaviour

* Connect timeout 2 s, total 5 s. A connection error, a timeout, a 502/503/504 or a
  proxy page opens the circuit breaker: calls fail with "unavailable" without a
  request for 10 s (or the `Retry-After`, up to 60 s), then one call probes.
* Error mapping (see the spec): 400/413/415/405/409 bad request, 403 denied, 429
  rate limited, 501 unconfigured, 500 internal, 503 unavailable, connection errors
  unavailable. The commands only see the error codes.
* Answers of the API server are not trusted: a 64 KiB size cap, a depth limit, typed
  and range checked fields, the bounds of the game's arrays; anything else is an
  internal error and never a crash.
* Text is converted at the boundary only: Latin1 to UTF-8 on the way out (control
  characters removed), UTF-8 to Latin1 on the way in (characters outside Latin1
  and malformed sequences become `?`).
* No password login on this backend (`RS_DataLoginPassword` answers
  "unconfigured"); `rs_login_password 1` has no effect there. Device login works
  through `/login/start`, `/login/poll`, `/login/cancel`.

## Tests

See [../tests/README.md](../tests/README.md): `tests/run.sh unit` runs the unit tests of the http
backend (register signature against the spec's test vector, key file, error table, token handling,
breaker, every `RS_Data*` function with canned and hostile answers; `RS_UNIT_SANITIZE=1` adds
AddressSanitizer and UBSan), `tests/run.sh fake` is the self test of the bundled fake API, and
`tests/run.sh e2e` starts a real dedicated server and joins it with a fake player (registration,
device login, chat commands, a record submitted exactly once, outages and lost answers). The e2e
tests need the game assets named by `ODFE_BASEQ3_DIR` and `ODFE_DEFRAG_DIR` and are skipped without them.

`+set rs_test_commands 1` (command line only) adds the test command `rs_testrecord
<clientNum> <mstime> [count]`, which feeds ClientTimerStop lines into the record parser,
and switches the guard of the heavy commands off. It is for the e2e failure tests only.
