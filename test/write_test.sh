#!/bin/sh
# Parameter write against a simulated controller (v1.9.9): the real pump/readParams/doWrite of src/link.cpp
set -e
O=${TMPDIR:-/tmp}/write_test; mkdir -p $O
sed -n '/^static Kind pump(/,/^static void task(void \*)/p' src/link.cpp | sed '$d' > $O/link_part.inc
g++ -std=c++17 -Iinclude -I$O -o $O/t test/write_test.cpp && $O/t
