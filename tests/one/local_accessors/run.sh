#!/usr/bin/env bash
# run.sh <compiler> <SDK table> <SDK image> [mode 6 or 5] [work folder]: local variables with accessors, see ../items.sh
here=$(cd "$(dirname "$0")" && pwd) && exec bash "$here/../items.sh" "$here" "$@"
