#!/usr/bin/env bash
#
# Unit test of the pure record system helpers (rs_cmdlib.c: df time strings,
# argument parser, paging, chat/LIKE escaping, map name cleaning, the map
# feature tables and the rating range; rs_record_queue.c: the record delivery
# queue) and the reply formatters of the time/rank commands (rs_cmdlib.c: diff
# string, tie name list, the CET date of the record lists).
# No server and no network: the engine symbols are stubbed in stubs.c and
# the http transport is a mock.  The command modules are not linked here, they
# are only compiled with -Wall -Wextra -Werror.
#
# Usage: tests/unit/run_unit.sh

set -uo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
out=$repo/build/unit-recordsystem
cc=${CC:-cc}

mkdir -p "$repo/build"

sources=(
	"$here/test_cmdlib.c"
	"$here/stubs.c"
	"$repo/code/recordsystem/rs_cmdlib.c"
	"$repo/code/recordsystem/rs_data.c"
	"$repo/code/recordsystem/rs_data_null.c"
	"$repo/code/recordsystem/rs_err.c"
	"$repo/code/recordsystem/rs_data_http.c"
	"$repo/code/recordsystem/rs_http.c"
	"$repo/code/recordsystem/rs_utf8.c"
	"$repo/code/recordsystem/rs_crypto.c"
	"$repo/code/recordsystem/rs_thread.c"
	"$repo/code/recordsystem/rs_login.c"
	"$repo/code/libcjson/cJSON.c"
	"$repo/code/libmonocypher/monocypher.c"
	"$repo/code/libmonocypher/monocypher-ed25519.c"
	"$repo/code/qcommon/q_shared.c"
)
# RS_UNIT_SANITIZE=1 builds every test with AddressSanitizer and UBSan (the
# hostile answer tests of the http backend are meant to run like this once in a while)
sanitize=()
if [ "${RS_UNIT_SANITIZE:-0}" = 1 ]; then
	sanitize=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
includes=(-DUSE_RECORDSYSTEM -DDEDICATED -I"$repo/code" -I"$repo/code/qcommon" -I"$repo/code/server")

fail() {
	echo "UNIT FAILED: $*" >&2
	exit 1
}

# the record system files have to build without a warning under -Wextra, the
# engine file q_shared.c is only here for the string helpers
syntax_files=(
	"$repo/code/recordsystem/rs_cmdlib.c"
	"$repo/code/recordsystem/rs_data.c"
	"$repo/code/recordsystem/rs_data_null.c"
	"$repo/code/recordsystem/rs_err.c"
	"$repo/code/recordsystem/rs_data_http.c"
	"$repo/code/recordsystem/rs_cmd_mapinfo.c"
	"$repo/code/recordsystem/rs_cmd_who.c"
	"$repo/code/recordsystem/rs_cmd_servers.c"
	"$repo/code/recordsystem/rs_cmd_find.c"
	"$repo/code/recordsystem/rs_cmd_recent.c"
	"$repo/code/recordsystem/rs_cmd_ratemap.c"
	"$repo/code/recordsystem/rs_cmd_random.c"
	"$repo/code/recordsystem/rs_cmd_time.c"
	"$repo/code/recordsystem/rs_cmd_rank.c"
	"$repo/code/recordsystem/rs_cmd_ranktime.c"
	"$repo/code/recordsystem/rs_cmd_top.c"
	"$repo/code/recordsystem/rs_cmd_rankings.c"
	"$repo/code/recordsystem/rs_cmd_popular.c"
	"$repo/code/recordsystem/rs_cmd_user.c"
	"$repo/code/recordsystem/rs_cmd_compare.c"
	"$repo/code/recordsystem/rs_cmd_admin.c"
	"$repo/code/recordsystem/rs_cmd_challenge.c"
	"$repo/code/recordsystem/rs_login.c"
	"$repo/code/recordsystem/rs_cmd_login.c"
	"$repo/code/recordsystem/rs_record_queue.c"
	"$repo/code/recordsystem/rs_records.c"
	"$repo/code/recordsystem/rs_crypto.c"
	"$repo/code/recordsystem/rs_utf8.c"
	"$repo/code/recordsystem/rs_http.c"
	"$repo/code/recordsystem/rs_http_status.c"
)
echo "checking the record system helpers and map commands with -Wall -Wextra"
for src in "${syntax_files[@]}"; do
	"$cc" -fsyntax-only -std=gnu99 -Wall -Wextra -Werror "${includes[@]}" "$src" \
		|| fail "warning in $src"
done

# the curl transport needs the libcurl headers (the development ones are enough)
curl_cflags=$(pkg-config --silence-errors --cflags libcurl 2>/dev/null || true)
"$cc" -fsyntax-only -std=gnu99 -Wall -Wextra -Werror "${includes[@]}" $curl_cflags \
	"$repo/code/recordsystem/rs_http_curl.c" || fail "warning in rs_http_curl.c"

echo "building $out"
"$cc" -std=gnu99 -O1 -g -Wall "${sanitize[@]}" "${includes[@]}" "${sources[@]}" -o "$out" \
	|| fail "cannot compile the unit test"

"$out" || fail "unit test"

# the device login helpers are pure: no stubs, only q_shared.c
out_login=$repo/build/unit-recordsystem-login
echo "building $out_login"
"$cc" -std=gnu99 -O1 -g -Wall "${sanitize[@]}" "${includes[@]}" \
	"$here/test_login.c" "$repo/code/recordsystem/rs_login.c" "$repo/code/qcommon/q_shared.c" \
	-o "$out_login" || fail "cannot compile the device login unit test"
"$out_login" || fail "device login unit test"

# the record delivery queue (ordering, overflow, backoff, dedupe) is pure logic
out_queue=$repo/build/unit-recordsystem-queue
echo "building $out_queue"
"$cc" -std=gnu99 -O1 -g -Wall "${sanitize[@]}" "${includes[@]}" \
	"$here/test_record_queue.c" "$here/stubs.c" "$repo/code/recordsystem/rs_record_queue.c" \
	"$repo/code/recordsystem/rs_err.c" "$repo/code/qcommon/q_shared.c" \
	-o "$out_queue" || fail "cannot compile the record queue unit test"
"$out_queue" || fail "record queue unit test"

# the register-server signature primitives: SHA-256, base64url and the Ed25519
# key against the test vector of the in-game API spec; pure, only Monocypher
out_crypto=$repo/build/unit-recordsystem-crypto
echo "building $out_crypto"
"$cc" -std=gnu99 -O1 -g -Wall -Wextra "${sanitize[@]}" "${includes[@]}" \
	"$here/test_crypto.c" "$repo/code/recordsystem/rs_crypto.c" \
	"$repo/code/libmonocypher/monocypher.c" "$repo/code/libmonocypher/monocypher-ed25519.c" \
	-o "$out_crypto" || fail "cannot compile the crypto unit test"
"$out_crypto" || fail "crypto unit test"

# the http-only build must not link any client library besides the HTTP one
"$repo/scripts/check-rs-http-only.sh" || fail "the http-only build check failed"

# the HTTP session (register-server signature against the spec vector, key file,
# error table, token handling, breaker) and the Latin1/UTF-8 conversion; the
# transport is a function pointer, so no curl and no network
out_http=$repo/build/unit-recordsystem-http
echo "building $out_http"
"$cc" -std=gnu99 -O1 -g -Wall "${sanitize[@]}" "${includes[@]}" \
	"$here/test_http.c" "$here/stubs.c" \
	"$repo/code/recordsystem/rs_http.c" "$repo/code/recordsystem/rs_utf8.c" "$repo/code/recordsystem/rs_crypto.c" \
	"$repo/code/recordsystem/rs_thread.c" "$repo/code/recordsystem/rs_err.c" \
	"$repo/code/libcjson/cJSON.c" "$repo/code/libmonocypher/monocypher.c" "$repo/code/libmonocypher/monocypher-ed25519.c" \
	"$repo/code/qcommon/q_shared.c" \
	-pthread -o "$out_http" 2>/dev/null || fail "cannot compile the http unit test"
log_http=$repo/build/unit-recordsystem-http.log
if ! "$out_http" > "$log_http" 2>&1; then
	cat "$log_http" >&2
	fail "http unit test"
fi
tail -1 "$log_http"

# the HTTP backend of rs_data.h: a canned answer per function, the requests it
# builds, hostile answers (truncated, flipped, wrong types, huge numbers, invalid
# UTF-8, nesting, arrays above the bound); same transport mock, no network
out_data_http=$repo/build/unit-recordsystem-data-http
echo "building $out_data_http"
"$cc" -std=gnu99 -O1 -g -Wall "${sanitize[@]}" "${includes[@]}" \
	"$here/test_data_http.c" "$here/stubs.c" \
	"$repo/code/recordsystem/rs_data_http.c" "$repo/code/recordsystem/rs_http.c" "$repo/code/recordsystem/rs_utf8.c" \
	"$repo/code/recordsystem/rs_crypto.c" "$repo/code/recordsystem/rs_thread.c" "$repo/code/recordsystem/rs_err.c" \
	"$repo/code/libcjson/cJSON.c" "$repo/code/libmonocypher/monocypher.c" "$repo/code/libmonocypher/monocypher-ed25519.c" \
	"$repo/code/qcommon/q_shared.c" \
	-o "$out_data_http" 2>/dev/null || fail "cannot compile the http data unit test"
log_data_http=$repo/build/unit-recordsystem-data-http.log
if ! "$out_data_http" > "$log_data_http" 2>&1; then
	grep -v '^RecordSystem' "$log_data_http" | head -40 >&2
	fail "http data unit test"
fi
tail -1 "$log_data_http"
