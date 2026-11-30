#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Q2 Pod starts .n64/q2-n64: this script, which notes on the card, in q2-n64/q2-n64-start.log,
# that the player was started, then becomes the player (q2-n64.bin, by exec: the same process,
# so Q2 Pod's TERM and KILL reach it). Anything that stops the player before it opens its own
# log (q2-n64.log), such as the loader missing a library, is written here too.
dir=${0%/*}
data="${dir%/*}/q2-n64"
mkdir -p "$data" 2>/dev/null
log="$data/q2-n64-start.log"
{ date; echo "start: $0 $*"; id; uname -a; ls -l "$dir/q2-n64.bin"; } >"$log" 2>&1
exec "$dir/q2-n64.bin" "$@" 2>>"$log"
