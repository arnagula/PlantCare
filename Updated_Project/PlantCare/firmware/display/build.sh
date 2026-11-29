#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"

if (( $# < 1 || $# > 2 )); then
  echo "Usage: $0 <Waveshare libraries directory> [serial port]" >&2
  exit 2
fi
libraries=$1
port=${2:-}
fqbn="esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,PartitionScheme=app3M_fat9M_16MB"
output="PlantFace/build"

if [[ ! -f PlantFace/aws_secrets.h ]]; then
  echo "Create PlantFace/aws_secrets.h as described in PlantFace/README.md." >&2
  exit 2
fi
arduino-cli compile --fqbn "$fqbn" --libraries "$libraries" --output-dir "$output" PlantFace
if [[ -n "$port" ]]; then
  arduino-cli upload --fqbn "$fqbn" --port "$port" --input-dir "$output" PlantFace
fi
