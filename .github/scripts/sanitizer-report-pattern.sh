# shellcheck shell=bash
# The patterns that find a sanitizer report in a test log. Source this file.

# The first line of a report is one of:
#   ==1==ERROR: AddressSanitizer: <kind> on address 0x1 ...
#   ==1==ERROR: LeakSanitizer: detected memory leaks
#   ==1==WARNING: MemorySanitizer: <kind>
#   WARNING: ThreadSanitizer: <kind> (pid=1)
#   <file>:<line>:<column>: runtime error: <kind>: <detail> (UBSan)
# A crash is "==1==ERROR: <name>Sanitizer: SEGV on unknown address 0x1 ...".
# shellcheck disable=SC2034  # The scripts that source this file use the variables.
pattern='(ERROR|WARNING): [A-Za-z]+Sanitizer: |:[0-9]+:[0-9]+: runtime error: '
# ThreadSanitizer and MemorySanitizer print this line when they start the
# process again with a fixed address space layout. It is not a finding.
# shellcheck disable=SC2034
not_a_report='Sanitizer: memory layout is incompatible'
