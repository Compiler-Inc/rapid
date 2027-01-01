#!/bin/sh
# Builds and runs the tests of this package with the sanitizers: run.sh [arguments of main.c].
set -e
cd "$(dirname "$0")/../../.."
make -s -j8 SAN=1 build/san/tests/one/P42/test_all
exec build/san/tests/one/P42/test_all "$@"
