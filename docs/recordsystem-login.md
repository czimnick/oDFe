# Record system: in-game device login

This is the short reference of the login the record system server uses by
default. The API contract is the in-game API
([ingame-api/openapi.yaml](ingame-api/openapi.yaml)); the game server uses only the calls listed below.
All calls go through the data layer (`rs_data.h`), so the login is the device login
of the http backend (see `docs/recordsystem-http.md`). The http backend has no
password login.

## Flow

1. The player types `!login` (or `login`, no arguments). The game asks the API server for
   a one-time code (`POST /login/start` with the player name, the address and the client
   number of the slot). The code has 8 characters and is shown as `XXXX-XXXX`.
2. The code is printed to that player only (a `print`, not a chat) with the
   confirm URL of `rs_login_url` (default `https://q3df.org/link`) and the
   10 minute validity.
3. The player opens the URL while logged in, enters the code and
   confirms. The API server marks the code as confirmed for the player's account.
4. One batch poll every 3 s asks the API server for the pending codes of this server
   (`POST /login/poll`, at most 64 codes per poll). A confirmed code is consumed once; the
   answer carries the account. The main thread applies the login with the same messages
   as a password login would. The bookkeeping of the account (last login, server) is
   one call, `POST /user/touch-login`, made in its own job only after the login was
   accepted, so a code that fails the slot checks does not change the account.
5. Deny/cancel, expiry, a code that was already consumed or one of another server answer the
   player and drop the pending state. Expired codes are never applied.

## Calls of the game server

| call | when |
| --- | --- |
| `POST /login/start` | `!login`: a new code for the slot. A new start of a slot invalidates the previous code of that slot. |
| `POST /login/poll` | the batch poll, one call for all pending codes of this server, every 3 s while a code is pending |
| `POST /login/cancel` | disconnect, slot reset or server shutdown cancel a pending code (the cancel never blocks the game) |
| `POST /user/touch-login` | the bookkeeping after an accepted login |

Binding checks: the code belongs to this server, the slot generation and the player
address of the slot are unchanged. A start that completes for a slot that was reset or
reconnected in the meantime cancels its own code the same way.

Limits of a start (all in `rs_login.h`, the same on every backend):

* one start per 5 s and five starts per 10 min per bare player IP. The table
  (64 entries, least recently used evicted) is kept outside the client slot, so
  a connect/`!login`/disconnect loop of one address does not get a fresh budget
  and a server session change does not reset it either,
* server wide at most 30 starts per minute and 64 pending codes,
* the cleanup of expired pending codes runs at most once per 60 s.

If the API cannot start a login (it is unavailable or refuses the request), the player
gets `login service not available (contact an admin)` and the reason is logged. The
game keeps running; the next `!login` tries again.

## Operator trust

`rs_login_url` is set by the server operator and is printed to the player as
the page where the code is entered. A malicious operator can point it at a
phishing page that collects the code. That is inherent to a self hosted server.
What the device login removes is the password: the player never types a password in
the game, so an operator can at most bind a slot of a player who gave away a
code, never learn the account password. The game server holds no database
credentials; a code is confirmed only on the API server's confirm page, so a server cannot confirm a
login for a player on its own. Check `rs_login_url` of a server you do not trust,
and never share a code.

## CVars

| cvar | default | meaning |
| --- | --- | --- |
| `rs_login_url` | `https://q3df.org/link` | confirm page printed with the code |
| `rs_login_password` | `0` | `0`: `login <user> <pass>` is swallowed and answered with the device login hint; `1`: the username/password login is accepted where the data backend has passwords (the http backend has none, so there it has no effect) |

## Server demos

A server demo records the reliable server commands of the player, so a `!login`
typed during a recorded run would put its code into the demo file. The code
line therefore carries `RS_LOGIN_DEMO_MARKER` (`^7^7`, two colour codes the
client renders as nothing), and `RS_DemoWriteServerCommands()` skips a command
that contains that marker while its sequence number keeps advancing like the
existing oversized-command skip. The player reads the same text, the other
`!login` prints (URL, validity, "never share") stay in the demo. The warning
`Never share this code. Only enter it yourself on <rs_login_url>.` is printed
with the code for the same reason.

## Rollout

The API server must implement the device login operations of the OpenAPI spec before the
game servers use `!login`. A game server
that starts earlier keeps running; `!login` answers `login service not available (contact
an admin)` until the API answers the login calls.
