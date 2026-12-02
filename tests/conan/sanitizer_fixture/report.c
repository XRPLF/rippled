#include <expected.h>

#include <stdio.h>

int report(char const *label) { return puts(label) < 0; }
