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

awk -v log_file="${log}" -v limit="${limit}" -v pattern="${pattern}" -v not_a_report="${not_a_report}" '
    BEGIN { printf "" > log_file }
    $0 ~ pattern && $0 !~ not_a_report && ++reports > limit {
        message = "Stopped the tests after " limit " sanitizer reports."
        print "::error title=Sanitizer report limit::" message
        print message >> log_file
        exit 1
    }
    { print; print >> log_file; fflush() }
'
