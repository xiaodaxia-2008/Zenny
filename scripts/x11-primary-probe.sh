#!/usr/bin/env bash
# Verifies that xclip can own and serve the PRIMARY selection under a display.
#
# Usage (virtual display):
#   xvfb-run -a -f /tmp/zenny-xauth \
#     bash -c 'XAUTHORITY=/tmp/zenny-xauth bash scripts/x11-primary-probe.sh'
set -u
if [ -z "${DISPLAY:-}" ]; then
  echo "no DISPLAY; run under xvfb-run" >&2
  exit 77
fi
printf 'hello world' | xclip -selection primary
sleep 0.5
readback=$(xclip -selection primary -o)
echo "read back: [$readback]"
[ "$readback" = "hello world" ]
