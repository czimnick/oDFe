# Getting started: a game server on the HTTP backend

Step by step for a local test of an oDFe server against an API server. Background and all failure
rules: [recordsystem-http.md](recordsystem-http.md). The API contract is
[ingame-api/openapi.yaml](ingame-api/openapi.yaml). Config template:
[recordsystem.cfg.example](recordsystem.cfg.example).

The http backend has no database password on the game server. The only secret is a key file the
server creates itself; the operator of the API server approves that key once.

## 1. What you need

An API server that implements [ingame-api/openapi.yaml](ingame-api/openapi.yaml) (q3df.org is the
reference deployment). For a local test use the bundled fake, which implements the operations the
server needs with seeded synthetic data:

```bash
pip install -r tests/requirements.txt
python3 tests/fake_api/fake_api.py --port 8443 --approval auto
```

It serves plain http (accepted for `localhost` only) or https when you pass `--cert` and `--key`
(then set `rs_api_ca` to the certificate if it is self signed). Its API is
`http://localhost:8443/api/ingame`; see [../tests/README.md](../tests/README.md).

## 2. The server binary

The record system build is `oDFe.rs.ded.*`, found in `build/release-<os>-<arch>-rs/`. To build it (needs libcurl only):

```bash
make -j8 BUILD_CLIENT=0 USE_RECORDSYSTEM=1
```

## 3. The config

1. Copy `docs/recordsystem.cfg.example` to `<test_Server>/defrag/recordsystem.cfg` (in the
   directory that is `fs_homepath`, the one that holds `defrag/`).
2. Add `exec recordsystem.cfg` to your `server.cfg`, or pass it with `+exec` (step 4).

The important lines are `set rs_data_backend http`, `rs_api_url` and `rs_login_url`. Point the two
URLs at your API server (for the bundled fake: `http://localhost:8443/api/ingame`). Nothing else
needs to change.

## 4. First start and the key

Start the server with the backend on the command line (it is latched):

```bash
cd <test_Server>
<path to>/oDFe.rs.ded.aarch64 +set fs_game defrag +set dedicated 2 +set net_port 27960 \
    +set rs_data_backend http +exec server.cfg +exec recordsystem.cfg +map st1
```

(Use your usual start line; only the two `rs_` parts are new.)

How the key is made: nothing to do by hand. At the first start the server

1. creates `<fs_homepath>/defrag/rs_server.key`: 32 random bytes from the operating system
   (an Ed25519 seed), file mode 0600, created exclusively (an existing file is never replaced);
2. derives the public key and registers with `POST /register-server`, signed with the key;
3. prints the **key fingerprint** (8 hex characters, for example `56475aa7`) in the console,
   and again while the registration is pending.

Keep the file: it is the identity of the server. Never copy it to a second server (a second
address means a new approval). A lost file means a new key and a new approval. Check it:

```bash
ls -l <fs_homepath>/defrag/rs_server.key    # -rw------- , 32 bytes
```

Type `rs_status` in the server console (or `rcon rs_status`): it shows `pending approval` and
the fingerprint.

## 5. Approval

The operator of the API server compares the fingerprint of the console with the pending entry
(name and address in the entry are only claims) and approves the key. A key of a known server
can replace the old one, which keeps the history of that server.

With the bundled fake the approval is automatic. To see the pending state start it with
`--approval pending`, and switch later with:

```bash
curl -X POST http://localhost:8443/_test/approval -d '{"mode":"auto"}'
```

No restart is needed: the server calls again within 30 to 60 s and receives a token.
`rs_status` then shows `registered as server N, token age ..`.

## 6. Check it

1. Connect with a Quake 3 client. The chat commands (`!time`, `!top`, `!rank`, `!compare`,
   `!popular`, ...) answer from the API server. `rs_dbtest` pings the API.
2. Device login: type the login command of the game. The server shows a code (`XXXX-XXXX`)
   and the page `rs_login_url`. The player opens that page of the API server while logged in,
   enters the code and confirms. With the fake, confirm the code yourself:
   `curl -X POST http://localhost:8443/_test/confirm -d '{"code":"ABCD1234","userid":42}'`
   (the code without the dash). The server binds your slot within about 3 s.
3. Records: finish a map as a logged in player. The record is sent with
   `POST /records/submit`; the announcement line (rank / new record) comes back and is said in
   the chat. `rs_status` shows the record queue (`queued, dropped, delivered, rejected`).
4. Outage: stop the API server and finish a map. The record waits in the queue (256 entries, lost on
   a server restart) and is delivered once the API server is back, exactly once.

## 7. What to know

| situation | what you see |
|---|---|
| API server down at start | `rs_status`: `api: down`, the server keeps retrying; the game works |
| not approved yet | `pending approval`, retry about every 60 s |
| `403 denied` / disabled | the server stops calling and tries every 5 minutes |
| address changed (new IP or a restart on another host) | approval is revoked, `reapproval_pending`: the operator approves again |
| 10 servers already pending | `503 queue_full`, retried with backoff |

* Heavy commands (`!popular`, a `map/find` with a common fragment, `!beaten`) can take several
  seconds on a large data set.
* The test of players from `127.0.0.1` shares the per-address limit of the login start (one per
  5 s per address).
* A reset of the identity: stop the server, delete `defrag/rs_server.key`, start, and have the new
  key approved (as a replacement of the old server if its history should be kept).
