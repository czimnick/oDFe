#!/bin/sh
#
# Guard of the record system build (make ... USE_RECORDSYSTEM=1). The record
# system reaches its data service over http only, so no database client may
# reach the binary by accident:
#
#   1. rs_data.h (the data layer ABI) and the headers it includes pull in no
#      MySQL/MariaDB client header;
#   2. the binary has no mysql_ symbol and links no MySQL client library.
#
# Usage: scripts/check-rs-http-only.sh [<path to oDFe.rs.ded binary>]
#
# Without an argument only the header check runs (that is the part
# tests/unit/run_unit.sh calls); with a binary both run.  Exit status 0 =
# gate green.

set -u

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
rs=$repo/code/recordsystem

fail() {
	printf 'check-rs-http-only: FAILED: %s\n' "$*" >&2
	exit 1
}

# --- 1. headers ---------------------------------------------------------------

hits=$(cd "$rs" && grep -nE '^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"][^>"]*(mysql|mariadb)[^>"]*[>"]' *.h 2>/dev/null || true)
if [ -n "$hits" ]; then
	printf '%s\n' "$hits" >&2
	fail "a record system header includes a MySQL/MariaDB client header"
fi

# the preprocessed closure of rs_data.h names no database client header either
closure=$(cc -E -DUSE_RECORDSYSTEM -DDEDICATED -I"$repo/code" -I"$repo/code/qcommon" -I"$repo/code/server" \
	"$rs/rs_data.h" 2>/dev/null | grep -E '^# [0-9]+ "' | sed -E 's/^# [0-9]+ "([^"]*)".*/\1/' | sort -u)
if [ -z "$closure" ]; then
	fail "cannot preprocess rs_data.h"
fi
bad=$(printf '%s\n' "$closure" | grep -E '(^|/)(mysql|mariadb)[^/]*$|/(mysql|mariadb)/' || true)
if [ -n "$bad" ]; then
	printf '%s\n' "$bad" >&2
	fail "rs_data.h includes a MySQL/MariaDB client header"
fi
printf 'check-rs-http-only: rs_data.h includes no database client header (%s files in its closure)\n' \
	"$(printf '%s\n' "$closure" | wc -l | tr -d ' ')"

if [ $# -eq 0 ]; then
	exit 0
fi

# --- 2. the binary ------------------------------------------------------------

bin=$1
[ -f "$bin" ] || fail "no such binary: $bin"
command -v nm >/dev/null 2>&1 || fail "nm is required"

syms=$(nm "$bin" 2>/dev/null | grep -iE '(^|[ _.])(mysql_|mariadb_|ma_pvio|mysql_stmt)' || true)
if [ -n "$syms" ]; then
	printf '%s\n' "$syms" | head -20 >&2
	fail "mysql_ symbols in $bin"
fi

case "$(uname -s)" in
Darwin)
	libs=$(otool -L "$bin" 2>/dev/null || true)
	;;
*)
	libs=$(ldd "$bin" 2>/dev/null || true)
	;;
esac
if printf '%s\n' "$libs" | grep -qiE 'libmariadb|libmysql'; then
	printf '%s\n' "$libs" | grep -iE 'libmariadb|libmysql' >&2
	fail "$bin links a MySQL client library"
fi

printf 'check-rs-http-only: %s has no mysql_ symbols and no MySQL client library\n' "$bin"
