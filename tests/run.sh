#!/usr/bin/env bash
#
# Entry point of the record system tests.
#
#   tests/run.sh unit     the C unit suites (a C compiler, libcurl headers; no network)
#   tests/run.sh fake     the self test of the fake API (python, no game server, no assets)
#   tests/run.sh e2e      the end-to-end tests against a real dedicated server (needs game assets)
#   tests/run.sh          unit + fake + e2e (e2e is skipped without assets)
#
# The python tests run in tests/.venv, which this script creates from tests/requirements.txt.
# See tests/README.md for the environment variables of the e2e tests.

set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
venv=$here/.venv

python_tests() {
	if [ ! -x "$venv/bin/python" ]; then
		python3 -m venv "$venv"
		"$venv/bin/pip" -q install -r "$here/requirements.txt"
	fi
	"$venv/bin/python" -m pytest "$@"
}

case "${1:-all}" in
unit) bash "$here/unit/run_unit.sh" ;;
fake) python_tests "$here/fake_api" -q ;;
e2e) python_tests "$here/e2e" -q ;;
all)
	bash "$here/unit/run_unit.sh"
	python_tests "$here/fake_api" "$here/e2e" -q
	;;
*)
	echo "usage: $0 [unit|fake|e2e|all]" >&2
	exit 2
	;;
esac
