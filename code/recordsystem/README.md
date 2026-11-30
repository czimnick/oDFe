# recordsystem (native record system of the oDFe dedicated server)

Native record system of the engine. Test suites: `tests/README.md`.
Device login: `docs/recordsystem-login.md`. Backend setup for a server: `docs/recordsystem-http.md` and
`docs/recordsystem-getting-started.md`. The in-game API of q3df.org is described by its public OpenAPI contract.

## Layout
- `rs_main.c` lifecycle/frame hooks, cvars; `rs_client.c` per-slot table with generation counters; `rs_thread.c`, `rs_jobs.c` worker pool,
  job + completion queues (workers never call engine functions; `work()` runs on a worker, `done()` on the main thread).
- `rs_data.h` the data layer (plain structs, blocking functions, `rs_err_t`) that the commands call from worker threads. Commands, jobs
  and lifecycle code call `RS_Data*()` only and never know which backend answers.
- `rs_data.c` forwards every call to the backend selected at start: cvar `rs_data_backend` (latched), looked up by name in the table
  `rs_data_backends[]`. `rs_data_backend.h` defines the interface of a backend, `rs_data_backend_t`, and the default value.
- The backends of this tree: `rs_data_http.c` (the in-game API of q3df.org; every function is one API call, cJSON parsing with strict
  type/range/bound checks) and `rs_data_null.c` (answers every call with "unavailable", so the record system stays inactive).
- The http backend: `rs_http.c` its session (Ed25519 server key file, signed register-server, token, re-register on 401, breaker,
  error mapping; no curl), `rs_http_curl.c` the libcurl transport (one easy handle per worker, 2 s connect / 5 s total, TLS verify on),
  `rs_http_status.c` the main thread side (status snapshot, heartbeat scheduler, `rs_status` lines), `rs_crypto.c` SHA-256/base64url/
  Ed25519, `rs_utf8.c` the Latin1 <-> UTF-8 boundary.
- Vendored: `code/libcjson` (cJSON, MIT) and `code/libmonocypher` (Monocypher, BSD-2/CC0).
- `rs_records.c` the `ClientTimerStop:` parser, `rs_record_queue.c` the bounded delivery queue of finished runs; `rs_demo.c` native
  server demos; `rs_security.c`, `rs_anticheat.c`, `rs_forcelogin.c`; `rs_chat.c` chat command dispatcher; `rs_cmd_*.c` the commands;
  `rs_cmdlib.c` shared helpers.
- Build: `make -j8 BUILD_CLIENT=0 USE_RECORDSYSTEM=1` (CMake option `USE_RECORDSYSTEM` kept in sync). It needs libcurl and produces
  `oDFe.rs.ded.<arch>`. Static build and the libcurl prefix: BUILD.md, "Record system server".

## Adding a data backend
A backend is one new source file and one line in the table of `rs_data.c`. Nothing else in the record system changes.

1. Create `code/recordsystem/rs_data_<name>.c`. Include `rs_data_backend.h` and define one `const rs_data_backend_t`:
   - `name`: the value of the cvar `rs_data_backend`.
   - `Usable`: whether the backend may start. Required.
   - the hooks `ServerId`, `MapStart`, `StatusFrame`, `StatusPrint`, `CheatLogName` may be `NULL`; `pingLabel` is the label
     `rs_dbtest` prints in front of the backend's version string.
   - every function pointer after the hooks, in the order of the struct: the `RS_Data*()` functions of `rs_data.h`, then `Init`,
     `Shutdown`, `Frame`, `ThreadInit`, `ThreadEnd`, `IsDown`, `DownSeconds`, `Ping`. They are called without a check, so each one
     must be set. `rs_data_null.c` is the complete example of answers when a backend cannot serve a call.
2. Declare it in `rs_data_backend.h`: `extern const rs_data_backend_t rs_data_backend_<name>;`.
3. Add `&rs_data_backend_<name>,` to `rs_data_backends[]` in `rs_data.c`.
4. Add the source file to the record system sources of the Makefile and of CMakeLists.txt, next to the other `rs_data_*.c` files.
5. Add a unit suite with canned answers next to `tests/unit/test_data_http.c` and call it from `tests/unit/run_unit.sh`.

Rules for a backend:
- It is the only code that talks to its data store. Its words (URLs, field names, error codes) stay in its own file;
  `rs_data.h` and the commands speak in plain structs and `rs_err_t`.
- Answers from the outside are untrusted: every field is checked (type, range, size, bounds of the game's arrays) before it reaches
  a command.
- The backend is chosen once, on the main thread, before the first call, and never changed. Worker threads only call its functions.
- Document the new value in `docs/recordsystem.cfg.example` and in the cvar help of `rs_main.c`.

## How we test changes (read before changing anything)
1. **Compile warnings.** `-Wall -Wextra -Werror -fsyntax-only` on every changed `rs_*.c`; also build with the record system OFF
   (plain `make BUILD_CLIENT=0` in a scratch `BUILD_DIR`, deleted afterwards): the no-op hooks must still compile. Zero warnings.
2. **Unit tests** (no server, no network, a few seconds): `tests/run.sh unit`. Pure helpers, parsers, formatters, the
   device login helpers, the delivery queue, the http session and the http data layer with canned answers. New pure logic gets a
   test in `tests/unit/`. `RS_UNIT_SANITIZE=1` adds AddressSanitizer and UBSan.
3. **Fake API self test** (python, no server): `tests/run.sh fake`. It must stay green whenever `docs/ingame-api/openapi.yaml` or
   the fake changes: every request and answer is validated against the spec.
4. **End-to-end** for every change to commands, `rs_chat.c`, `rs_client.c`, `rs_jobs.c`, `rs_cmdlib.c`, the data layer or the
   http session: `tests/run.sh e2e` (a real dedicated server and a fake player against the fake API; needs game assets, see
   `tests/README.md`). It covers registration, device login, chat commands, a finish line run and the outage cases (API down,
   refused and lost answers of a submit).
5. **Security-sensitive changes** (login, chat echo, rcon, server demos, parsing of API answers): a read-only review pass by a second
   agent or person that attacks the code (injection, leaks into log/demo/chat, replay, races, DoS). Past reviews found real bugs
   this way.

Do not claim "tested" for things that were not run. Windows (MinGW/Schannel) and the GitHub CI workflow are not covered by any run
in this tree; say so in a report.

## Process
Commit after the quick run and the suites that the change touches are green. Security-relevant code gets the review of point 6.

## API contract
The in-game API is a public OpenAPI contract between this code and the API server of q3df.org. This tree only knows that
contract (operations, request and response fields); a change of the contract needs a matching change of `rs_data_http.c`.
