#!/usr/bin/env bash
set -euo pipefail

# Copy standard input to standard output and to a log, and stop before the
# report that exceeds the limit. The program that writes to this script then
# gets SIGPIPE, so a test run with very many reports ends early.
# Usage: <test program> 2>&1 | limit-sanitizer-reports.sh <log> <limit>

log="${1:?usage: $0 <log> <limit>}"
limit="${2:?usage: $0 <log> <limit>}"

# shellcheck source=.github/scripts/sanitizer-report-pattern.sh
source "$(dirname "${BASH_SOURCE[0]}")/sanitizer-report-pattern.sh"

# mawk holds back the lines of a pipe until a block is full, unless it is
# interactive. The job log must be live, and the last lines of a test that
# hangs must not be lost.
awk=(awk)
if [[ "$(awk -W version 2>&1 </dev/null)" == mawk* ]]; then
    awk+=(-W interactive)
fi

# awk reads the values from the environment, because it changes a backslash in
# a -v value, and a Windows path has backslashes.
# shellcheck disable=SC2016  # The text in single quotes is the awk program.
LOG_FILE="${log}" LIMIT="${limit}" PATTERN="${pattern}" NOT_A_REPORT="${not_a_report}" "${awk[@]}" '
    BEGIN {
        log_file = ENVIRON["LOG_FILE"]
        limit = ENVIRON["LIMIT"] + 0
        pattern = ENVIRON["PATTERN"]
        not_a_report = ENVIRON["NOT_A_REPORT"]
        printf "" > log_file
    }
    $0 ~ pattern && $0 !~ not_a_report && ++reports > limit {
        message = "Stopped the tests after " limit " sanitizer reports."
        print "::error title=Sanitizer report limit::" message
        print message >> log_file
        exit 1
    }
    { print >> log_file; fflush(log_file); print; fflush() }
'
