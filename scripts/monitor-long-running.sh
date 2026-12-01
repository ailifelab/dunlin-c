#!/bin/sh
set -eu
printf '%s\n' 'Read dunlin-compact/plugins/agent/loop.c. Review allocation/free, NULL checks and return values. Report findings with line numbers.' 'Record time to first output, progress events, Stop response, and terminal status. A short run does not verify the ten-second checkpoint.'
if [ "$#" -eq 1 ]; then
  test -f "$1"
  awk '/model\.progress|model_progress|agent\.warning|context\.compact|terminal/ {print}' "$1"
fi
