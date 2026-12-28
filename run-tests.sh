#!/bin/sh
# Builds the relay without the GUI and runs relay_selftest.py against it.
# Runs anywhere a C compiler and Python 3 are available; CI runs it on Linux.
set -e
cd "$(dirname "$0")"
CC=${CC:-cc}
mkdir -p build
$CC -O2 -Wall -Wextra -o build/relay_selftest relay_selftest.c relay.c
python3 relay_selftest.py build/relay_selftest
