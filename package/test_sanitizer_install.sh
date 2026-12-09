#!/usr/bin/env bash
set -euo pipefail

# Test the installed package of a sanitizer build.
# Usage: test_sanitizer_install.sh <asan|ubsan|tsan>

sanitizer="$1"

# The package must work with the options and suppressions that are compiled in.
if env | grep -E '^[A-Z]+SAN_OPTIONS='; then
    echo "A sanitizer variable is set, so this does not test the package." >&2
    exit 1
fi

# Not a pipeline: with pipefail, a failing xrpld would hide a report.
status=0
version="$(xrpld --version 2>&1)" || status=$?
echo "${version}"
if grep -E 'SUMMARY: [A-Za-z]+Sanitizer' <<<"${version}"; then
    echo "xrpld --version printed a sanitizer report." >&2
    exit 1
fi
if ((status != 0)); then
    echo "xrpld --version stopped with status ${status}." >&2
    exit 1
fi

# A TSan finding cannot fail a job yet. TSan also exits with 66 after a crash,
# which the DEADLYSIGNAL line shows.
allowed=0
if [[ "${sanitizer}" == tsan ]]; then
    allowed=66
fi

config=/etc/xrpld/xrpld.cfg
log="$(mktemp)"
trap 'echo "Output of the server:"; cat "${log}"' EXIT
xrpld --standalone --silent --conf "${config}" >"${log}" 2>&1 &
server=$!
while ((SECONDS < 240)) && kill -0 "${server}" 2>/dev/null; do
    output="$(xrpld --conf "${config}" server_info 2>/dev/null || true)"
    if [[ "${output}" != *'"status" : "success"'* ]]; then
        sleep 2
        continue
    fi
    # The server may have stopped already.
    kill "${server}" 2>/dev/null || true
    status=0
    wait "${server}" || status=$?
    if grep -E '[A-Za-z]+Sanitizer:DEADLYSIGNAL' "${log}" >/dev/null; then
        echo "The server crashed, and stopped with status ${status}." >&2
        exit 1
    fi
    if ((status != 0 && status != allowed)); then
        echo "The server stopped with status ${status}." >&2
        exit 1
    fi
    echo "The server stopped with status ${status}."
    exit 0
done
echo "The server did not answer." >&2
exit 1
