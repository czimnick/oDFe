#!/bin/sh
#
# Smoke test of the record system server binary (oDFe.rs.ded): starts it as a
# dedicated server for a moment and requires the "RecordSystem: initialized"
# line in its output.  It needs no game assets and no data service: only the
# start-up line of the record system is checked.
#
# The engine refuses to start without baseq3 paks, so the script builds a
# throw-away basepath with nine empty pk3 files and a minimal default.cfg.
#
# Usage: scripts/smoke-recordsystem.sh <binary> [timeout seconds]
# The output is taken from stdout and from the engine's qconsole.log.
# Exit: 0 when the line was printed, 1 otherwise (the log is printed then).

set -eu

bin=${1:-}
timeout_s=${2:-120}

if [ -z "$bin" ] || [ ! -x "$bin" ]; then
	echo "usage: $0 <oDFe.rs.ded binary> [timeout seconds]" >&2
	exit 2
fi

case $bin in
/* | [A-Za-z]:[\\/]*) ;;
*) bin=$(pwd)/$bin ;;
esac

# on MSYS2 the engine is a native Windows binary and needs a Windows path;
# elsewhere cygpath does not exist and the path is used as-is
to_os_path() {
	if command -v cygpath >/dev/null 2>&1; then
		cygpath -w "$1"
	else
		printf '%s\n' "$1"
	fi
}

# the engine's command parser reads "//" as a comment start, so a basepath
# with a double slash would be cut short
smoke_tmp=${TMPDIR:-/tmp}
smoke_tmp=${smoke_tmp%/}
work=$(mktemp -d "$smoke_tmp/odfe-rs-smoke.XXXXXX") || exit 1
log=$work/server.log
pid=

cleanup() {
	if [ -n "$pid" ]; then
		kill "$pid" 2>/dev/null || true
		wait "$pid" 2>/dev/null || true
	fi
	rm -rf "$work"
}
trap cleanup EXIT INT TERM

mkdir -p "$work/baseq3" "$work/home"

# an empty zip archive is 22 bytes: the engine reads it as a pak with no files
for i in 0 1 2 3 4 5 6 7 8; do
	printf 'PK\005\006\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000' \
		>"$work/baseq3/pak$i.pk3"
done
printf 'seta sv_pure 0\n' >"$work/baseq3/default.cfg"

"$bin" +set fs_basepath "$(to_os_path "$work")" \
	+set fs_homepath "$(to_os_path "$work/home")" \
	+set dedicated 1 +set rs_data_backend http +set rs_api_url http://127.0.0.1:9/api/ingame +set net_enabled 0 +set ttycon 0 +set logfile 1 +quit >"$log" 2>&1 &
pid=$!

# the server quits by itself (+quit); wait for it, but never for ever
i=0
while [ "$i" -lt "$timeout_s" ]; do
	if ! kill -0 "$pid" 2>/dev/null; then
		break
	fi
	sleep 1
	i=$((i + 1))
done
if kill -0 "$pid" 2>/dev/null; then
	echo "smoke: $bin did not exit within ${timeout_s}s" >&2
	kill -9 "$pid" 2>/dev/null || true
	pid=
	echo "----- server log -----" >&2
	cat "$log" >&2 || true
	exit 1
fi
wait "$pid" 2>/dev/null || true
pid=

# the Windows server is a GUI-subsystem binary without stdout, so its output
# is read from the engine's own console log (<homepath>/<fs_game>/qconsole.log)
cat "$work"/home/*/qconsole.log >>"$log" 2>/dev/null || true

if grep -q "RecordSystem: initialized" "$log"; then
	echo "smoke: PASS ($bin)"
	grep "RecordSystem:" "$log" || true
	exit 0
fi

echo "smoke: FAIL, no 'RecordSystem: initialized' in the server log" >&2
echo "----- server log -----" >&2
cat "$log" >&2 || true
exit 1
