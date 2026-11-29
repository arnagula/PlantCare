#!/bin/bash
# Builds (and with "upload" also flashes) a sketch for the Waveshare ESP32-S3-Touch-AMOLED-1.8.
#   ./build.sh PlantFace [upload]
set -e
cd "$(dirname "$0")"
SKETCH=${1:-PlantFace}
L=~/esp-dl/ws/ESP32-S3-Touch-AMOLED-1.8-main/examples/arduino/libraries
F="esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,PartitionScheme=app3M_fat9M_16MB"
OUT=build-$SKETCH
~/.local/bin/arduino-cli compile --fqbn $F \
  --library $L/GFX_Library_for_Arduino --library $L/Arduino_DriveBus --library $L/Adafruit_XCA9554 \
  --library $L/Adafruit_BusIO --library $L/SensorLib --library $L/XPowersLib \
  --output-dir $OUT $SKETCH
if [ "$2" = upload ]; then
  P=$(ls /dev/ttyACM* | head -1)
  UP="$HOME/.local/bin/arduino-cli upload --fqbn $F -p $P --input-dir $OUT $SKETCH"
  if [ -w "$P" ]; then $UP; else sg dialout -c "$UP"; fi  # sg only until the user is in the dialout group
fi
