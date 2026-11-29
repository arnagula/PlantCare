// Types used in function signatures; they live here so the Arduino prototype generator sees them first.
#pragma once
#include <stdint.h>

enum Mood : uint8_t { HAPPY, REGULAR, SAD };
enum Conn : uint8_t { C_ONLINE, C_WIFI_CONNECTING, C_NO_WIFI, C_MQTT_CONNECTING, C_NO_BROKER, C_STALE, C_COUNT };

// The plant's primary condition, from the report's "state" (or its first issue).
enum Cond : uint8_t {
  CND_NONE,  // not a known condition name
  CND_HAPPY,
  CND_THIRSTY,
  CND_TOO_WET,
  CND_LOW_LIGHT,
  CND_TOO_HOT,
  CND_TOO_COLD,
  CND_WATERING,
  CND_SOAKING,
  CND_RESERVOIR,  // check the water reservoir
  CND_OFFLINE,    // the sensor node is offline
  CND_INVALID,    // readings are invalid or implausible
  CND_UNKNOWN,    // the analysis cannot tell (e.g. no telemetry yet)
  CND_STALE,      // the measurements are too old (data_status "stale")
};

enum Icon : uint8_t { ICON_DOT, ICON_DROP, ICON_SUN, ICON_THERMO, ICON_SNOW, ICON_MOON, ICON_TANK, ICON_QUESTION, ICON_PLUG };

// How a condition name looks on screen; the table is CONDS in PlantFace.ino.
struct CondInfo {
  Cond cond;
  const char *keys;  // accepted names, space-separated
  const char *label;
  Icon icon;
  uint8_t r, g, b;
};

// Every visual knob of the scene; blended toward a target each frame.
struct Look {
  float smile, open, wave, droop, brow, blush, sleep;     // face
  float health, stemA, leafMid, leafSpread, leafLen, bud;  // plant
  float gray, dim, heat, chill;                            // whole scene color
  float wet, dry;                                          // soil
};

struct RGBf {
  float r, g, b;
};
