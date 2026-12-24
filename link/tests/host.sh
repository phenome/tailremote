#!/bin/bash
set -eu
output=$("$1" --display HEADLESS-1 2>&1 </dev/null) && exit 1
test "$output" = "Could not display the private link. Sharing stopped."

# The adjacent worker accepts Wayland output names of at most 63 bytes.
output=$(HOST="$1" script -qec 'exec "$HOST" --display 0000000000000000000000000000000000000000000000000000000000000000' /dev/null </dev/null) && exit 1
[[ "$output" == *"Run as your desktop user with --display OUTPUT"* ]]
