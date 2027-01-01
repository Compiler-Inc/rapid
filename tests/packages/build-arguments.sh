#!/bin/bash
# Build once per package toolchain. Use the driver's option and response file rules.
here=$(cd "$(dirname "$0")" && pwd) || exit 1
driver=$here/../../compiler
exec cc -std=c11 -D_DARWIN_C_SOURCE -Wall -Wextra -Werror -I"$driver" "$here/arguments.c" \
  "$driver/driver_args.c" "$driver/driver_options.c" -o "${1:?output path}"
