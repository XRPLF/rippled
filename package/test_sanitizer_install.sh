#!/usr/bin/env bash
set -euo pipefail

# Test the installed package of a sanitizer build.
# Usage: test_sanitizer_install.sh <asan|msan|tsan|ubsan>

sanitizer="$1"
work="$(mktemp -d)"

# Print a message and a log file, and stop.
fail() {
    local message="$1" log="$2"
    cat "${log}"
    echo "${message}" >&2
    exit 1
}

# The pattern finds a report in the output of a process of the package.
report='SUMMARY: [A-Za-z]+Sanitizer|runtime error:'

# The package must work with the options and suppressions that are compiled in.
if env | grep -E '^[A-Z]+SAN_OPTIONS='; then
    echo "A sanitizer variable is set, so this does not test the package." >&2
    exit 1
fi

# Fail if a process of the package crashed, stopped with a failure or has a report.
# Usage: check <name> <status> <log>
check() {
    local name="$1" exit_status="$2" log="$3"
    # TSan exits with the status of a finding after a crash, and this line tells them apart.
    if grep -E '[A-Za-z]+Sanitizer:DEADLYSIGNAL' "${log}" >/dev/null; then
        fail "The ${name} crashed, and stopped with status ${exit_status}." "${log}"
    fi
    if ((exit_status != 0)); then
        fail "The ${name} stopped with status ${exit_status}." "${log}"
    fi
    # Every build stops at a finding, so a report with status 0 is an error.
    if grep -E "${report}" "${log}" >/dev/null; then
        fail "The ${name} has a report, and stopped with status ${exit_status}." "${log}"
    fi
}

config=/etc/xrpld/xrpld.cfg
xrpld --standalone --silent --conf "${config}" >"${work}/server.log" 2>&1 &
server=$!
answered=false
# The client log must exist when the server stops before the first request.
: >"${work}/client.log"
while ((SECONDS < 240)) && kill -0 "${server}" 2>/dev/null; do
    client_status=0
    # The log keeps the output of each attempt, so that a crash of a client is
    # not lost when a later attempt gets an answer.
    output="$(xrpld --conf "${config}" server_info 2>>"${work}/client.log")" || client_status=$?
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
    # The client log can show the cause.
    cat "${work}/client.log"
    fail "The server did not stop." "${work}/server.log"
fi
status=0
wait "${server}" || status=$?
if [[ "${answered}" == false ]]; then
    # The client log can show the cause.
    cat "${work}/client.log"
    fail "The server did not answer." "${work}/server.log"
fi
# The client is the same binary, so it can have a finding of its own.
check client "${client_status}" "${work}/client.log"
check server "${status}" "${work}/server.log"
echo "The server stopped with status ${status}."

# 'xrpld --sanitizer' causes one finding in a function of ${source_file}. The
# report must name the function, the file and a line, which needs the debug
# symbols and, for a Clang build, a symbolizer. A suppression that names either
# must hide the finding.
source_file=src/xrpld/app/main/SanitizerSelfTest.cpp
case "${sanitizer}" in
    asan) function=sanitizerSelfTestLeak type=leak variable=LSAN_OPTIONS ;;
    msan) function=sanitizerSelfTestUninitialized ;;
    tsan) function=sanitizerSelfTestRace type=race variable=TSAN_OPTIONS ;;
    ubsan) function=sanitizerSelfTestOverflow type=signed-integer-overflow variable=UBSAN_OPTIONS ;;
    *)
        echo "The sanitizer ${sanitizer} has no self-test here." >&2
        exit 1
        ;;
esac

# The pattern matches "#1 0x1 in f() /a.cpp:1" (ASan, MSan, UBSan) and
# "#1 f() /a.cpp:1 (xrpld+0x1)" (TSan).
frame="^ +#[0-9]+ .*${function}.* /[^ ]*${source_file}:[0-9]+"
# 'xrpld --sanitizer' prints this line when the self-test returns.
returned='The sanitizer self-test returned.'
# TSan can miss the race, so retry twice.
found=false
for attempt in 1 2 3; do
    status=0
    xrpld --sanitizer >"${work}/report.log" 2>&1 || status=$?
    if grep -E "${frame}" "${work}/report.log"; then
        found=true
        break
    fi
    echo "Run ${attempt}: no frame of the report names ${function} with ${source_file}." >&2
done
if [[ "${found}" == false ]]; then
    fail "The report does not name ${function} with ${source_file}." "${work}/report.log"
fi
# A build stops at its finding, so the self-test fails and does not return.
# LeakSanitizer reports at the exit, so the self-test of ASan returns and then
# fails.
if ((status == 0)) || { [[ "${sanitizer}" != asan ]] && grep -F "${returned}" "${work}/report.log" >/dev/null; }; then
    fail "The self-test did not stop at the finding (status ${status})." "${work}/report.log"
fi

if [[ "${sanitizer}" == msan ]]; then
    # MSan has no suppressions, so no suppression run follows that fails if the
    # self-test crashed.
    if ! grep -q 'MemorySanitizer: use-of-uninitialized-value' "${work}/report.log"; then
        fail "The report is not a use of an uninitialized value." "${work}/report.log"
    fi
    exit 0
fi

for template in "${function}" "${source_file}"; do
    echo "${type}:${template}" >"${work}/test.supp"
    status=0
    env "${variable}=suppressions=${work}/test.supp" xrpld --sanitizer >"${work}/suppressed.log" 2>&1 || status=$?
    if ((status != 0)) || grep -E "${report}" "${work}/suppressed.log"; then
        fail "The suppression ${type}:${template} did not match (status ${status})." "${work}/suppressed.log"
    fi
    # This proves that the line exists, so its absence above shows a stop.
    if ! grep -F "${returned}" "${work}/suppressed.log" >/dev/null; then
        fail "The line '${returned}' is not in the output of the self-test." "${work}/suppressed.log"
    fi
    echo "The suppression ${type}:${template} matched."
done
