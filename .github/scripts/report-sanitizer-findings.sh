#!/usr/bin/env bash
set -euo pipefail

# Count the sanitizer reports in test logs, by sanitizer and kind.
# Usage: report-sanitizer-findings.sh <log>...
# A log that does not exist is skipped, because its test step did not run.
# ThreadSanitizer reports give a warning. A report of another sanitizer gives
# an error and status 1.

# The first line of a report is one of:
#   ==1==ERROR: AddressSanitizer: <kind> on address 0x1 ...
#   ==1==ERROR: LeakSanitizer: detected memory leaks
#   ==1==WARNING: MemorySanitizer: <kind>
#   WARNING: ThreadSanitizer: <kind> (pid=1)
#   <file>:<line>:<column>: runtime error: <kind>: <detail> (UBSan)
# A crash is "==1==ERROR: <name>Sanitizer: SEGV on unknown address 0x1 ...".
pattern='(ERROR|WARNING): [A-Za-z]+Sanitizer: |:[0-9]+:[0-9]+: runtime error: '

reports="$(cat "$@" 2>/dev/null | grep -E "${pattern}" || true)"
if [[ -z "${reports}" ]]; then
    echo 'No sanitizer findings.'
    exit 0
fi

# Reduce each line to "<sanitizer>: <kind>", without addresses, numbers and process ids.
kinds="$(sed -E '
    /: runtime error: /{
        s/^.*: runtime error: ([^:]*).*$/\1/
        s/0x[0-9a-f]+|-?[0-9]+/N/g
        s/^/UndefinedBehaviorSanitizer: /
    }
    s/^.*(ERROR|WARNING): ([A-Za-z]+Sanitizer: )/\2/
    s/ \(pid=[0-9]+\)$//
    s/ on (unknown )?address.*$//
    s/ on 0x.*$//
    s/0x[0-9a-f]+/N/g
' <<<"${reports}" | sort | uniq -c | sort -rn)"
summary="$(awk '{ count = $1; $1 = ""; sub(/^ /, ""); printf "%s%s %s", (NR > 1 ? ", " : ""), count, $0 }' <<<"${kinds}")"
message="$(wc -l <<<"${reports}" | tr -d ' ') reports: ${summary}"

# A ThreadSanitizer finding cannot fail a job yet.
if grep -v ' ThreadSanitizer: ' <<<"${kinds}" >/dev/null; then
    echo "::error title=Sanitizer findings::${message}"
    exit 1
fi
echo "::warning title=Sanitizer findings::${message}"
