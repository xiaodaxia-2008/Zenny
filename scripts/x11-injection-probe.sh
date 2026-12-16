#!/usr/bin/env bash
# Probes X11 text injection against xev.
#
# Usage (virtual display):
#   xvfb-run -a -f /tmp/zenny-xauth \
#     bash -c 'XAUTHORITY=/tmp/zenny-xauth bash scripts/x11-injection-probe.sh'
set -u
if [ -z "${DISPLAY:-}" ]; then
  echo "no DISPLAY; run under xvfb-run" >&2
  exit 77
fi
log=$(mktemp)
xev >"$log" 2>&1 &
xev_pid=$!
sleep 2
window=$(grep -o 'Outer window is 0x[0-9a-f]*' "$log" | head -1 | grep -o '0x[0-9a-f]*')
echo "window=$window"
if [ -z "$window" ]; then
  cat "$log"
  kill "$xev_pid" 2>/dev/null
  exit 1
fi
xdotool windowfocus "$window"
sleep 1
xdotool type zenny
sleep 1
kill "$xev_pid" 2>/dev/null
wait "$xev_pid" 2>/dev/null
presses=$(grep -c KeyPress "$log")
echo "keypress=$presses"
grep -m 5 -E 'keysym .*XLookupString gives' "$log"
rm -f "$log"
[ "$presses" -ge 5 ]

