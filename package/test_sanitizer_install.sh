#!/usr/bin/env bash
set -euo pipefail

# Test the installed package of a sanitizer build.
# Usage: test_sanitizer_install.sh <asan|msan|tsan|ubsan>

sanitizer="$1"
work="$(mktemp -d)"

# Print a message and a log file, and stop.
fail() {
    cat "$2"
    echo "$1" >&2
    exit 1
}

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
# Print the log of a process that stopped with an accepted finding.
# Usage: check <name> <status> <log>
check() {
    if grep -E '[A-Za-z]+Sanitizer:DEADLYSIGNAL' "$3" >/dev/null; then
        fail "The $1 crashed, and stopped with status $2." "$3"
    fi
    if (($2 != 0 && $2 != allowed)); then
        fail "The $1 stopped with status $2." "$3"
    fi
    # Every build but the TSan one stops at a finding, so a report with status 0 is an error.
    if [[ "${sanitizer}" != tsan ]] && grep -E 'SUMMARY: [A-Za-z]+Sanitizer|runtime error:' "$3" >/dev/null; then
        fail "The $1 has a report, and stopped with status $2." "$3"
    fi
    # The job log is the only place that keeps an accepted finding.
    if (($2 != 0)); then
        cat "$3"
    fi
}

config=/etc/xrpld/xrpld.cfg
xrpld --standalone --silent --conf "${config}" >"${work}/server.log" 2>&1 &
server=$!
answered=false
while ((SECONDS < 240)) && kill -0 "${server}" 2>/dev/null; do
    client_status=0
    output="$(xrpld --conf "${config}" server_info 2>"${work}/client.log")" || client_status=$?
    if [[ "${output}" == *'"status" : "success"'* ]]; then
        answered=true
        break
    fi
    sleep 2
done
# The server may have stopped already.
kill "${server}" 2>/dev/null || true
# A server that does not stop must fail here, where its output is printed.
for ((second = 0; second < 60; second++)); do
    kill -0 "${server}" 2>/dev/null || break
    sleep 1
done
if kill -KILL "${server}" 2>/dev/null; then
    fail "The server did not stop." "${work}/server.log"
fi
status=0
wait "${server}" || status=$?
if [[ "${answered}" == false ]]; then
    fail "The server did not answer." "${work}/server.log"
fi
# The client is the same binary, so it can have a finding of its own.
check client "${client_status}" "${work}/client.log"
check server "${status}" "${work}/server.log"
echo "The server stopped with status ${status}."

# 'xrpld --sanitizer' causes one finding in a function of ${source_file}. The
# report must name the function, the file and a line, which needs the debug
# symbols and a symbolizer. A suppression that names either must hide the finding.
source_file=src/xrpld/app/main/SanitizerSelfTest.cpp
show_stack=()
case "${sanitizer}" in
    asan) function=sanitizerSelfTestLeak type=leak variable=LSAN_OPTIONS ;;
    # MSan has no suppressions.
    msan) function=sanitizerSelfTestUninitialized type='' ;;
    tsan) function=sanitizerSelfTestRace type=race variable=TSAN_OPTIONS ;;
    ubsan)
        function=sanitizerSelfTestOverflow type=signed-integer-overflow variable=UBSAN_OPTIONS
        # UBSan only prints the stack of a finding with this option.
        show_stack=(UBSAN_OPTIONS=print_stacktrace=1)
        ;;
    *)
        echo "The sanitizer ${sanitizer} has no self-test here." >&2
        exit 1
        ;;
esac

# The pattern matches "#1 0x1 in f() /a.cpp:1" (ASan, MSan, UBSan) and
# "#1 f() /a.cpp:1 (xrpld+0x1)" (TSan).
frame="^ +#[0-9]+ .*${function}.* /[^ ]*${source_file}:[0-9]+"
# TSan can miss the race, so retry twice.
found=false
for attempt in 1 2 3; do
    env "${show_stack[@]}" xrpld --sanitizer >"${work}/report.log" 2>&1 || true
    if grep -E "${frame}" "${work}/report.log"; then
        found=true
        break
    fi
    echo "Run ${attempt}: no frame of the report names ${function} with ${source_file}." >&2
done
if [[ "${found}" == false ]]; then
    fail "The report does not name ${function} with ${source_file}." "${work}/report.log"
fi

if [[ -z "${type}" ]]; then
    # No suppression run follows that fails if the self-test crashed.
    if ! grep -E 'MemorySanitizer: use-of-uninitialized-value' "${work}/report.log" >/dev/null; then
        fail "The report is not a use of an uninitialized value." "${work}/report.log"
    fi
    exit 0
fi

for template in "${function}" "${source_file}"; do
    echo "${type}:${template}" >"${work}/test.supp"
    status=0
    env "${variable}=suppressions=${work}/test.supp" xrpld --sanitizer >"${work}/suppressed.log" 2>&1 || status=$?
    if ((status != 0)) || grep -E 'SUMMARY: [A-Za-z]+Sanitizer|runtime error:' "${work}/suppressed.log"; then
        fail "The suppression ${type}:${template} did not match (status ${status})." "${work}/suppressed.log"
    fi
    echo "The suppression ${type}:${template} matched."
done
