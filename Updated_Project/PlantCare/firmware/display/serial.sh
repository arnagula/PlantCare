#!/bin/bash
# Sends serial commands to the board, GAP seconds apart (default 4), then keeps listening; everything is shown and saved to serial.log.
#   ./serial.sh <seconds to listen at the end> [command ...]      e.g.  ./serial.sh 10 demo demo status
cd "$(dirname "$0")"
P=$(ls /dev/ttyACM* | head -1)
T=${1:-10}
MON="$HOME/.local/bin/arduino-cli monitor -p $P --config 115200 --quiet"
shift
{
  sleep 2
  printf '\n'  # the first line after opening the port can be lost
  for c in "$@"; do
    printf '%s\n' "$c"
    sleep "${GAP:-4}"
  done
  sleep "$T"
} | if [ -w "$P" ]; then $MON; else sg dialout -c "$MON"; fi | tee serial.log
