#!/usr/bin/env bash
set -euo pipefail

# Count the sanitizer reports in test logs, by sanitizer and kind.
# Usage: report-sanitizer-findings.sh <log>...
# A log that does not exist is skipped, because its test step did not run.
# A report gives an error and status 1.

# shellcheck source=.github/scripts/sanitizer-report-pattern.sh
source "$(dirname "${BASH_SOURCE[0]}")/sanitizer-report-pattern.sh"

: "${1:?usage: $0 <log>...}"

reports="$(cat "$@" 2>/dev/null | grep -E "${pattern}" | grep -v "${not_a_report}" || true)"
if [[ -z "${reports}" ]]; then
    echo 'No sanitizer findings.'
    exit 0
fi

# Reduce each line to "<sanitizer>: <kind>", without addresses, numbers and process ids.
kinds="$(sed -E '
    /: runtime error: /{
        s/^.*: runtime error: //
        # The kind ends at ": ". A type name can have "::".
        s/: .*$//
        s/0x[0-9a-f]+|-?[0-9]+/N/g
        s/^/UndefinedBehaviorSanitizer: /
        # The rules below are for the other sanitizers.
        b
    }
    s/^.*(ERROR|WARNING): ([A-Za-z]+Sanitizer: )/\2/
    s/ \(pid=[0-9]+\)$//
    s/ on (unknown )?address.*$//
    s/ on 0x.*$//
    s/0x[0-9a-f]+/N/g
' <<<"${reports}" | sort | uniq -c | sort -rn)"
summary="$(awk '{ count = $1; $1 = ""; sub(/^ /, ""); printf "%s%s %s", (NR > 1 ? ", " : ""), count, $0 }' <<<"${kinds}")"
message="$(wc -l <<<"${reports}" | tr -d ' ') reports: ${summary}"

echo "::error title=Sanitizer findings::${message}"
exit 1
