#!/usr/bin/env bash
set -euo pipefail

# Start the server of the installed package of a sanitizer build.
# Usage: test_sanitizer_install.sh <asan|ubsan|tsan>

sanitizer="$1"

# The package must work with the options and suppressions that are compiled in.
if env | grep -E '^[A-Z]+SAN_OPTIONS='; then
    echo "A sanitizer variable is set, so this does not test the package." >&2
    exit 1
fi

# A TSan finding cannot fail a job yet. TSan also exits with 66 after a crash,
# which the DEADLYSIGNAL line shows.
allowed=0
if [[ "${sanitizer}" == tsan ]]; then
    allowed=66
fi

# Fail if a process of the package crashed or stopped with a status that is not expected.
# Usage: check <name> <status> <log>
check() {
    if grep -E '[A-Za-z]+Sanitizer:DEADLYSIGNAL' "$3" >/dev/null; then
        echo "The $1 crashed, and stopped with status $2." >&2
        exit 1
    fi
    if (($2 != 0 && $2 != allowed)); then
        echo "The $1 stopped with status $2." >&2
        exit 1
    fi
}

config=/etc/xrpld/xrpld.cfg
log="$(mktemp)"
client_log="$(mktemp)"
trap 'echo "Output of the server:"; cat "${log}"; echo "Output of the client:"; cat "${client_log}"' EXIT
xrpld --standalone --silent --conf "${config}" >"${log}" 2>&1 &
server=$!
while ((SECONDS < 240)) && kill -0 "${server}" 2>/dev/null; do
    client_status=0
    # The log keeps the output of each attempt, so that a crash of a client is
    # not lost when a later attempt gets an answer.
    output="$(xrpld --conf "${config}" server_info 2>>"${client_log}")" || client_status=$?
    if [[ "${output}" != *'"status" : "success"'* ]]; then
        sleep 2
        continue
    fi
    # The client is the same binary, so it can have a finding of its own.
    check client "${client_status}" "${client_log}"
    # The server may have stopped already.
    kill "${server}" 2>/dev/null || true
    # A server that does not stop must fail here, where its output is printed.
    for ((second = 0; second < 60; second++)); do
        kill -0 "${server}" 2>/dev/null || break
        sleep 1
    done
    if kill -KILL "${server}" 2>/dev/null; then
        echo "The server did not stop." >&2
        exit 1
    fi
    status=0
    wait "${server}" || status=$?
    check server "${status}" "${log}"
    echo "The server stopped with status ${status}."
    exit 0
done
echo "The server did not answer." >&2
exit 1
