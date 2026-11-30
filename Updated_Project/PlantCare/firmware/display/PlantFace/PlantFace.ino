// Plant Face for the Waveshare ESP32-S3-Touch-AMOLED-1.8.
// A potted plant whose face shows how a real plant is doing. Condition reports arrive as JSON from AWS IoT Core
// (MQTT over TLS, see Network.ino); the face follows the mood, the condition and the connection state.
//   hold the screen     report details: state, issues, reason, timestamp, connection
//   BOOT or PWR (short) show / hide the report details
//   tap the plant       it winks
//   tap the top bar, or hold BOOT 1 s    settings: brightness, volume, battery, network, Wi-Fi setup
// Serial commands (115200) for testing without the cloud are listed in Network.ino.

#include <Arduino.h>
#include <Wire.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <Adafruit_XCA9554.h>
#include "ESP_I2S.h"
#include "Arduino_GFX_Library.h"
#include "Arduino_DriveBus_Library.h"
#include "SensorQMI8658.hpp"
#include "es8311.h"
#define XPOWERS_CHIP_AXP2101
#include "XPowersLib.h"

// ---------------------------------------------------------------- pins
#define LCD_SDIO0 4
#define LCD_SDIO1 5
#define LCD_SDIO2 6
#define LCD_SDIO3 7
#define LCD_SCLK 11
#define LCD_CS 12
#define IIC_SDA 15
#define IIC_SCL 14
#define TP_INT 21
#define BOOT_BTN 0
#define I2S_MCK_IO 16
#define I2S_BCK_IO 9
#define I2S_DI_IO 10
#define I2S_WS_IO 45
#define I2S_DO_IO 8
#define SPK_PA 46

#define W 368
#define H 448
#define HUD_H 40

// Screen-space gravity from raw accelerometer readings (in g).
#define GRAV_X(ax, ay) (-(ay))
#define GRAV_Y(ax, ay) (ax)

// ---------------------------------------------------------------- fonts (4-bit antialiased, see tools/genfonts.py)
struct Glyph {
  uint32_t off;
  uint8_t w, h;
  int8_t x, y;  // top-left offset from the pen position on the baseline
  uint8_t adv;
};
struct Font {
  const uint8_t *bits;
  const Glyph *glyphs;
  uint8_t ascent, descent;
};
#include "fonts.h"
#include "plant_types.h"

// ---------------------------------------------------------------- hardware
Adafruit_XCA9554 expander;
SensorQMI8658 qmi;
I2SClass i2s;
Preferences prefs;
XPowersPMU pmu;
static bool pmuOk = false;

// The board ships in two hardware versions; setup() picks one by probing the touch chip.
//   original: SH8601 panel + FT3168 touch (I2C 0x38)
//   V2:       CO5300 panel + CST820 touch (I2C 0x15)
Arduino_DataBus *bus = new Arduino_ESP32QSPI(LCD_CS, LCD_SCLK, LCD_SDIO0, LCD_SDIO1, LCD_SDIO2, LCD_SDIO3);
Arduino_OLED *panel = nullptr;
Arduino_Canvas *canvas = nullptr;  // every frame is drawn here, then pushed to the panel
uint16_t *fb = nullptr;            // canvas framebuffer

std::shared_ptr<Arduino_IIC_DriveBus> IIC_Bus = std::make_shared<Arduino_HWIIC>(IIC_SDA, IIC_SCL, &Wire);
std::unique_ptr<Arduino_IIC> touch;
void touchISR(void) { touch->IIC_Interrupt_Flag = true; }

static bool i2cPresent(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

// ---------------------------------------------------------------- sound
// Sounds are synthesized in their own task so i2s.write() never stalls the animation.
enum SoundId : uint8_t { SND_CLICK, SND_GO, SND_HAPPY, SND_OK, SND_SAD, SND_CHIRP, SND_DOWN };
struct SoundEvent {
  SoundId id;
  float amp;
};
static QueueHandle_t soundQ;
static bool audioOk = false;
static es8311_handle_t codec = nullptr;
static int volumePct = 70, brightPct = 90;  // user settings, saved in prefs
#define SR 16000

static void play(SoundId id, float amp = 1.0f) {
  if (!audioOk || volumePct == 0) return;
  SoundEvent e = { id, amp };
  xQueueSend(soundQ, &e, 0);
}

static void writeTone(int16_t *buf, float f0, float f1, float ms, float amp, bool square) {
  int n = (int)(SR * ms / 1000), i = 0;
  float ph = 0;
  while (i < n) {
    int chunk = min(256, n - i);
    for (int k = 0; k < chunk; k++, i++) {
      float t = (float)i / n;
      float f = f0 + (f1 - f0) * t;
      ph += 2 * PI * f / SR;
      float s = square ? (sinf(ph) > 0 ? 0.6f : -0.6f) : sinf(ph);
      float env = (1 - t) * (1 - t) * min(1.0f, i / 40.0f);
      int16_t v = (int16_t)(s * env * amp * 12000);
      buf[2 * k] = v;
      buf[2 * k + 1] = v;
    }
    i2s.write((uint8_t *)buf, chunk * 4);
  }
}

static void audioTask(void *) {
  static int16_t buf[512];
  SoundEvent e;
  for (;;) {
    if (xQueueReceive(soundQ, &e, portMAX_DELAY) != pdTRUE) continue;
    switch (e.id) {
      case SND_CLICK: writeTone(buf, 2200, 1400, 22, e.amp, false); break;
      case SND_GO:
        writeTone(buf, 880, 880, 90, 0.7f, false);
        writeTone(buf, 1320, 1320, 140, 0.7f, false);
        break;
      case SND_HAPPY: {
        const float notes[] = { 523, 659, 784, 1047 };
        for (int i = 0; i < 4; i++) writeTone(buf, notes[i], notes[i], i == 3 ? 260 : 90, 0.8f, false);
        break;
      }
      case SND_OK:
        writeTone(buf, 660, 660, 120, 0.7f, false);
        writeTone(buf, 660, 660, 180, 0.7f, false);
        break;
      case SND_SAD:
        writeTone(buf, 660, 600, 240, 0.7f, false);
        writeTone(buf, 520, 420, 460, 0.7f, false);
        break;
      case SND_CHIRP:
        writeTone(buf, 1800, 2900, 70, 0.6f, false);
        writeTone(buf, 2400, 3300, 60, 0.5f, false);
        break;
      case SND_DOWN:
        writeTone(buf, 700, 700, 110, 0.6f, true);
        writeTone(buf, 470, 470, 220, 0.6f, true);
        break;
    }
  }
}

static void audioInit() {
  pinMode(SPK_PA, OUTPUT);
  digitalWrite(SPK_PA, HIGH);
  i2s.setPins(I2S_BCK_IO, I2S_WS_IO, I2S_DO_IO, I2S_DI_IO, I2S_MCK_IO);
  if (!i2s.begin(I2S_MODE_STD, SR, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH)) {
    Serial.println("I2S init failed, no sound");
    return;
  }
  es8311_handle_t es = es8311_create(0, ES8311_ADDRRES_0);
  const es8311_clock_config_t clk = { false, false, true, SR * 256, SR };
  if (!es || es8311_init(es, &clk, ES8311_RESOLUTION_16, ES8311_RESOLUTION_16) != ESP_OK) {
    Serial.println("ES8311 init failed, no sound");
    return;
  }
  es8311_sample_frequency_config(es, clk.mclk_frequency, clk.sample_frequency);
  codec = es;
  es8311_voice_volume_set(codec, volumePct, NULL);
  soundQ = xQueueCreate(8, sizeof(SoundEvent));
  xTaskCreatePinnedToCore(audioTask, "audio", 4096, NULL, 2, NULL, 0);
  audioOk = true;
}

static void applyVolume() {
  if (codec) es8311_voice_volume_set(codec, volumePct, NULL);
}


// ---------------------------------------------------------------- drawing
// Everything is drawn through these clipped primitives. The face screen is rendered band by band into a small
// buffer in internal RAM (fast to draw into and to push); the settings menu draws into the full PSRAM canvas.
struct Target {
  uint16_t *buf;  // indexed [y * W + x] in screen coordinates
  int y0, y1;     // rows that exist in buf
};
static Target T;
#define BAND_H 40
static uint16_t *patch = nullptr;  // W x BAND_H, internal DMA-capable RAM

static void targetBand(int y0, int h) {
  T = { patch - y0 * W, y0, y0 + h };
}
static void targetScreen() {
  T = { fb, 0, H };
}

static inline uint16_t blend565(uint16_t a, uint16_t b, uint8_t t) {  // t=0 -> a, 255 -> b
  int32_t ra = a >> 11, ga = (a >> 5) & 63, ba = a & 31;
  int32_t rb = b >> 11, gb = (b >> 5) & 63, bb = b & 31;
  return ((ra + ((rb - ra) * t >> 8)) << 11) | ((ga + ((gb - ga) * t >> 8)) << 5) | (ba + ((bb - ba) * t >> 8));
}

static inline bool rowsHit(float ya, float yb) {
  return yb >= T.y0 && ya < T.y1;
}

// Solid run of pixels x0..x1 (inclusive) on row y.
static inline void span(int y, int x0, int x1, uint16_t c) {
  if (y < T.y0 || y >= T.y1) return;
  if (x0 < 0) x0 = 0;
  if (x1 >= W) x1 = W - 1;
  uint16_t *row = T.buf + y * W;
  for (int x = x0; x <= x1; x++) row[x] = c;
}

// Run covering [xl, xr) with antialiased ends.
static void aaSpan(int y, float xl, float xr, uint16_t c) {
  if (y < T.y0 || y >= T.y1) return;
  xl = max(xl, 0.0f);
  xr = min(xr, (float)W);
  if (xr <= xl) return;
  uint16_t *row = T.buf + y * W;
  int il = (int)xl, ir = (int)xr;
  if (il == ir) {
    row[il] = blend565(row[il], c, (uint8_t)((xr - xl) * 255));
    return;
  }
  row[il] = blend565(row[il], c, (uint8_t)((il + 1 - xl) * 255));
  for (int i = il + 1; i < ir; i++) row[i] = c;
  if (ir < W && xr > ir) row[ir] = blend565(row[ir], c, (uint8_t)((xr - ir) * 255));
}

static void fillRect(int x, int y, int w, int h, uint16_t c) {
  for (int j = max(y, T.y0); j < min(y + h, T.y1); j++) span(j, x, x + w - 1, c);
}

static void fillEllipse(float cx, float cy, float rx, float ry, uint16_t c) {
  if (!rowsHit(cy - ry, cy + ry)) return;
  int ya = max((int)floorf(cy - ry), T.y0), yb = min((int)ceilf(cy + ry), T.y1 - 1);
  for (int y = ya; y <= yb; y++) {
    float d = (y + 0.5f - cy) / ry;
    if (d <= -1 || d >= 1) continue;
    float hw = rx * sqrtf(1 - d * d);
    aaSpan(y, cx - hw, cx + hw, c);
  }
}

static void fillCircle(float cx, float cy, float r, uint16_t c) {
  fillEllipse(cx, cy, r, r, c);
}

static void fillRoundRect(float x, float y, float w, float h, float r, uint16_t c) {
  if (!rowsHit(y, y + h)) return;
  int ya = max((int)ceilf(y), T.y0), yb = min((int)ceilf(y + h) - 1, T.y1 - 1);
  for (int j = ya; j <= yb; j++) {
    float d = max(y + r - (j + 0.5f), (j + 0.5f) - (y + h - r));  // distance into a corner zone
    float in = d > 0 ? r - sqrtf(max(0.0f, r * r - d * d)) : 0;
    aaSpan(j, x + in, x + w - in, c);
  }
}

// Non-antialiased so triangles that share an edge leave no seam.
static void fillTriangle(float x0, float y0, float x1, float y1, float x2, float y2, uint16_t c) {
  if (y0 > y1) { std::swap(x0, x1); std::swap(y0, y1); }
  if (y1 > y2) { std::swap(x1, x2); std::swap(y1, y2); }
  if (y0 > y1) { std::swap(x0, x1); std::swap(y0, y1); }
  if (!isfinite(x0 + x1 + x2 + y0 + y1 + y2) || !rowsHit(y0, y2) || y2 - y0 < 0.01f) return;
  int ya = max((int)ceilf(y0 - 0.5f), T.y0), yb = min((int)floorf(y2 - 0.5f), T.y1 - 1);
  for (int y = ya; y <= yb; y++) {
    float yc = y + 0.5f;
    float xa = x0 + (x2 - x0) * (yc - y0) / (y2 - y0);
    float xb = yc < y1 ? (y1 - y0 < 0.01f ? x1 : x0 + (x1 - x0) * (yc - y0) / (y1 - y0))
                       : (y2 - y1 < 0.01f ? x1 : x1 + (x2 - x1) * (yc - y1) / (y2 - y1));
    if (xa > xb) std::swap(xa, xb);
    span(y, (int)ceilf(xa - 0.5f), (int)floorf(xb - 0.5f), c);
  }
}

// Thick line as a row of discs; r scales the thickness so features can grow in and out.
static void thickLine(float x0, float y0, float x1, float y1, float r, uint16_t c) {
  if (r < 0.6f || !rowsHit(min(y0, y1) - r, max(y0, y1) + r)) return;
  int n = max(2, (int)(hypotf(x1 - x0, y1 - y0) / 2));
  for (int i = 0; i <= n; i++) fillCircle(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, r, c);
}

static void hairline(float x0, float y0, float x1, float y1, uint16_t c) {
  int n = max(1, (int)max(fabsf(x1 - x0), fabsf(y1 - y0)));
  for (int i = 0; i <= n; i++) {
    int x = (int)(x0 + (x1 - x0) * i / n), y = (int)(y0 + (y1 - y0) * i / n);
    if (y >= T.y0 && y < T.y1 && x >= 0 && x < W) T.buf[y * W + x] = c;
  }
}

// ---------------------------------------------------------------- text
static int glyphIndex(uint32_t cp) {
  if (cp >= 32 && cp <= 126) return cp - 32;
  if (cp == 0xB0) return 95;  // degree sign
  if (cp == 0xB7) return 96;  // middle dot
  return '?' - 32;
}

static uint32_t nextCp(const char *&s) {  // minimal UTF-8 decoder (1 and 2 byte sequences)
  uint8_t c = *s++;
  if (c < 0x80) return c;
  if ((c & 0xE0) == 0xC0 && (*s & 0xC0) == 0x80) return ((c & 0x1F) << 6) | (*s++ & 0x3F);
  while ((*s & 0xC0) == 0x80) s++;
  return '?';
}

static int textWidth(const Font &f, const char *s) {
  int w = 0;
  while (*s) w += f.glyphs[glyphIndex(nextCp(s))].adv;
  return w;
}

// Draws s with its baseline at y; returns the pen x after the last glyph.
static int drawText(const Font &f, int x, int y, const char *s, uint16_t color) {
  if (!rowsHit(y - f.ascent, y + f.descent)) return x + textWidth(f, s);
  while (*s) {
    const Glyph &g = f.glyphs[glyphIndex(nextCp(s))];
    const uint8_t *p = f.bits + g.off;
    int gx = x + g.x, gy = y + g.y;
    for (int j = 0, k = 0; j < g.h; j++) {
      int py = gy + j;
      if (py < T.y0 || py >= T.y1) {
        k += g.w;
        continue;
      }
      for (int i = 0; i < g.w; i++, k++) {
        uint8_t a = (p[k >> 1] >> ((k & 1) ? 0 : 4)) & 15;
        int px = gx + i;
        if (!a || px < 0 || px >= W) continue;
        uint16_t &d = T.buf[py * W + px];
        d = a == 15 ? color : blend565(d, color, a * 17);
      }
    }
    x += g.adv;
  }
  return x;
}

static void drawTextCentered(const Font &f, int cx, int y, const char *s, uint16_t color) {
  drawText(f, cx - textWidth(f, s) / 2, y, s, color);
}

// Word-wraps s into lines no wider than maxW; stops before going past maxY. Returns the next baseline.
static int drawWrapped(const Font &f, int x, int y, int maxW, int lineH, int maxY, const char *s, uint16_t color) {
  char line[128] = "", cand[160];
  while (*s && y <= maxY) {
    const char *w = s;
    while (*s && *s != ' ') s++;
    int wl = s - w;
    while (*s == ' ') s++;
    snprintf(cand, sizeof(cand), "%s%s%.*s", line, line[0] ? " " : "", wl, w);
    if (line[0] && textWidth(f, cand) > maxW) {
      drawText(f, x, y, line, color);
      y += lineH;
      snprintf(line, sizeof(line), "%.*s", wl, w);
    } else {
      strlcpy(line, cand, sizeof(line));
    }
  }
  if (line[0] && y <= maxY) {
    drawText(f, x, y, line, color);
    y += lineH;
  }
  return y;
}

// ---------------------------------------------------------------- power (AXP2101)
struct Battery {
  bool present, charging, usb;
  int pct, mv;
};
static Battery batt = { false, false, true, 0, 0 };
static bool pwrShortPress = false;

static void powerInit() {
  // Only reads/measurement and the PWR short-press interrupt; rails and charging are left as configured.
  pmuOk = pmu.begin(Wire, AXP2101_SLAVE_ADDRESS, IIC_SDA, IIC_SCL);
  if (!pmuOk) {
    Serial.println("AXP2101 not found: no battery info or PWR button");
    return;
  }
  pmu.enableBattDetection();
  pmu.enableBattVoltageMeasure();
  pmu.enableVbusVoltageMeasure();
  pmu.clearIrqStatus();
  pmu.enableIRQ(XPOWERS_AXP2101_PKEY_SHORT_IRQ);
}

static void readBattery() {
  if (!pmuOk) return;
  batt.present = pmu.isBatteryConnect();
  batt.charging = pmu.isCharging();
  batt.usb = pmu.isVbusIn();
  batt.mv = pmu.getBattVoltage();
  batt.pct = batt.present ? constrain(pmu.getBatteryPercent(), 0, 100) : 0;
}

static void pollPowerKey() {
  if (!pmuOk) return;
  pmu.getIrqStatus();
  if (pmu.isPekeyShortPressIrq()) pwrShortPress = true;
  pmu.clearIrqStatus();
}

static uint16_t battColor() {
  if (batt.charging) return RGB565(90, 200, 255);
  if (batt.pct > 50) return RGB565(60, 230, 110);
  if (batt.pct > 20) return RGB565(255, 200, 60);
  return RGB565(255, 70, 60);
}

// Battery glyph at (x, y), body w x h; shows "USB" when no battery is attached.
static void drawBatteryIcon(int x, int y, int w, int h) {
  uint16_t frame = RGB565(200, 200, 210);
  if (!batt.present) {
    drawText(h >= 30 ? F_TITLE : F_BOLD, x, y + h - 2, "USB", RGB565(90, 200, 255));
    return;
  }
  fillRoundRect(x, y, w, h, 3, frame);
  fillRect(x + 1, y + 1, w - 2, h - 2, 0);
  fillRect(x + w, y + h / 3, max(2, w / 12), h / 3, frame);
  int fw = (w - 4) * batt.pct / 100;
  if (fw > 0) fillRect(x + 2, y + 2, fw, h - 4, battColor());
  if (batt.charging) {  // small lightning bolt
    int cx = x + w / 2, cy = y + h / 2, s = h / 2 - 1;
    fillTriangle(cx + 1, cy - s, cx - s / 2, cy + 1, cx + 1, cy + 1, RGB565_WHITE);
    fillTriangle(cx - 1, cy + s, cx + s / 2, cy - 1, cx - 1, cy - 1, RGB565_WHITE);
  }
}

// ---------------------------------------------------------------- plant report
static const char *MOOD_NAME[] = { "HAPPY", "OKAY", "SAD" };
static uint16_t moodColor(Mood m) {
  return m == HAPPY ? RGB565(70, 220, 120) : m == REGULAR ? RGB565(255, 190, 60) : RGB565(255, 105, 90);
}

static const char *CONN_TEXT[] = { "Online", "Connecting to Wi-Fi...", "No Wi-Fi", "Connecting to AWS...",
                                   "AWS unreachable", "No new data" };
static Conn conn = C_WIFI_CONNECTING;
static char connNote[48] = "";  // replaces CONN_TEXT when set, e.g. "No new data for 42 min"
static const char *connText() {
  return connNote[0] ? connNote : CONN_TEXT[conn];
}
static uint16_t connColor(Conn c) {
  switch (c) {
    case C_ONLINE: return RGB565(70, 220, 120);
    case C_WIFI_CONNECTING:
    case C_MQTT_CONNECTING: return RGB565(255, 190, 60);
    case C_STALE: return RGB565(140, 150, 190);
    default: return RGB565(255, 80, 70);
  }
}

// Condition names as they may appear in "state" or "issues" (any case; spaces and dashes count as underscores).
// The team's message contract is not frozen yet, so each condition accepts a few spellings.
static const CondInfo CONDS[] = {
  { CND_HAPPY, "happy thriving healthy ok good", "Happy", ICON_DOT, 70, 220, 120 },
  { CND_THIRSTY, "thirsty dry needs_water low_moisture", "Thirsty", ICON_DROP, 90, 170, 255 },
  { CND_TOO_WET, "too_wet overwatered wet soggy", "Too wet", ICON_DROP, 60, 210, 200 },
  { CND_LOW_LIGHT, "low_light too_dark dark", "Low light", ICON_MOON, 255, 200, 60 },
  { CND_TOO_HOT, "too_hot hot", "Too hot", ICON_THERMO, 255, 100, 80 },
  { CND_TOO_COLD, "too_cold cold", "Too cold", ICON_SNOW, 110, 170, 255 },
  { CND_WATERING, "watering watering_now", "Watering", ICON_DROP, 90, 200, 255 },
  { CND_SOAKING, "checking_moisture", "Transition", ICON_DROP, 100, 190, 235 },
  { CND_RESERVOIR, "watering_fault reservoir_empty check_reservoir check_water_reservoir low_reservoir", "Check watering system", ICON_TANK, 255, 150, 60 },
  { CND_OFFLINE, "offline sensor_offline device_offline no_data", "Sensor offline", ICON_PLUG, 140, 150, 190 },
  { CND_INVALID, "invalid invalid_reading sensor_error sensor_fault", "Invalid reading", ICON_QUESTION, 255, 190, 60 },
  { CND_UNKNOWN, "unknown undetermined", "Unknown", ICON_QUESTION, 170, 175, 200 },
  { CND_STALE, "stale stale_data", "Data stale", ICON_PLUG, 140, 150, 190 },
  { CND_NONE, "low_humidity", "Low humidity", ICON_DROP, 180, 200, 230 },
  { CND_NONE, "too_much_light too_bright", "Too much light", ICON_SUN, 255, 140, 50 },
};

static const CondInfo *findCond(const char *name) {
  char n[32];
  size_t len = 0;
  for (; name[len] && len < sizeof(n) - 1; len++) n[len] = name[len] == ' ' || name[len] == '-' ? '_' : (char)tolower(name[len]);
  n[len] = 0;
  if (!len) return nullptr;
  for (auto &c : CONDS)
    for (const char *k = c.keys; *k;) {
      size_t kl = strcspn(k, " ");
      if (kl == len && !strncmp(k, n, len)) return &c;
      k += kl;
      while (*k == ' ') k++;
    }
  return nullptr;
}

#define MAX_ISSUES 4
struct Report {
  Mood mood;
  Cond cond;
  char ts[32], state[24], reason[120], mode[12];
  char issues[MAX_ISSUES][24];
  char invalid[40];  // invalid_fields, comma-separated
  int nIssues;
  time_t epoch;        // when it was published ("ts"); 0 if missing or unreadable
  time_t sampleEpoch;  // when the sensors were read ("sample_ts"), else epoch
  long freshS;         // freshness_timeout_s: no report for this long means the data is stale (0: STALE_MIN)
  uint32_t rxMs;       // millis() when it arrived
  bool test;           // injected over serial, not received from AWS
};
static Report rep;
static bool haveReport = false;
static float surprise = 0;  // eyes widen briefly when something changes

// One sample per condition, in the format the state topic carries. The serial "demo" command steps through them.
// Only "state" is really needed: "mood" defaults from the condition and the number of issues.
static const char *SAMPLES[] = {
  R"({"mood":"happy","state":"happy","issues":[],"reason":"Moisture 52%, light 9,800 lux and 23 °C are all in range"})",
  R"({"state":"thirsty","issues":["thirsty"],"reason":"Moisture 24% has been below the 30% threshold for 2 h"})",
  R"({"state":"too_wet","issues":["too_wet"],"reason":"Moisture 91% has been above 85% for 6 h"})",
  R"({"state":"low_light","issues":["low_light"],"reason":"380 lux has been below 1,000 lux for 3 h of daytime"})",
  R"({"state":"too_hot","issues":["too_hot"],"reason":"Air at 33.5 °C has been above 30 °C for 45 min"})",
  R"({"state":"too_cold","issues":["too_cold"],"reason":"Air at 12.8 °C has been below 15 °C for 1 h"})",
  R"({"state":"watering","issues":[],"reason":"Moisture 24% is below 30%: watering for 8 s"})",
  R"({"state":"reservoir_empty","issues":["reservoir_empty","thirsty"],"reason":"Moisture did not rise after watering: check the water reservoir"})",
  R"({"state":"offline","issues":["offline"],"reason":"No telemetry from the sensor node for 20 min"})",
  R"({"state":"invalid","issues":["invalid"],"reason":"Soil sensor reading 0 is implausible: check the wiring"})",
  R"({"state":"thirsty","issues":["thirsty","low_light","too_hot"],"reason":"Moisture 22% below 30% for 3 h, and only 400 lux"})",
};

static bool clockOk() {
  return time(nullptr) > 1735689600;  // set by NTP (later than 2025-01-01)
}

// Days since 1970-01-01 for a calendar date (H. Hinnant's days_from_civil).
static long daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  long era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
  long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

// "2026-11-02T14:05:03" (local time, see TZ_INFO) or with a "Z" / "+hh:mm" suffix -> Unix time; 0 if unreadable.
static time_t parseTs(const char *s) {
  int Y, M, D, h, m, n = 0;
  float sec;
  if (sscanf(s, "%d-%d-%d%*1[T ]%d:%d:%f%n", &Y, &M, &D, &h, &m, &sec, &n) != 6 || M < 1 || M > 12) return 0;
  const char *z = s + n;
  if (*z == 'Z' || ((*z == '+' || *z == '-') && isdigit(z[1]) && isdigit(z[2]))) {
    time_t t = daysFromCivil(Y, M, D) * 86400L + h * 3600L + m * 60L + (long)sec;
    if (*z != 'Z') {
      const char *p = z + 3;
      if (*p == ':') p++;
      int off = ((z[1] - '0') * 10 + (z[2] - '0')) * 3600 + (isdigit(p[0]) && isdigit(p[1]) ? ((p[0] - '0') * 10 + (p[1] - '0')) * 60 : 0);
      t -= *z == '+' ? off : -off;
    }
    return t;
  }
  struct tm tmv = {};
  tmv.tm_year = Y - 1900;
  tmv.tm_mon = M - 1;
  tmv.tm_mday = D;
  tmv.tm_hour = h;
  tmv.tm_min = m;
  tmv.tm_sec = (int)sec;
  tmv.tm_isdst = -1;
  return mktime(&tmv);
}

// Seconds since t (from the clock once NTP has set it), else since the report arrived.
static long ageS(time_t t) {
  if (!haveReport) return -1;
  if (t && clockOk()) {
    long a = (long)(time(nullptr) - t);
    if (a > -300) return max(0L, a);  // a timestamp far in the future means the sender's clock is off
  }
  return (long)((millis() - rep.rxMs) / 1000);
}

static long sampleAgeS() {  // since the sensors were read
  return ageS(rep.sampleEpoch);
}

static time_t tsValue(JsonVariant v, char *raw, size_t n) {  // ISO string or Unix seconds / milliseconds
  if (v.is<const char *>()) {
    if (raw) strlcpy(raw, v.as<const char *>(), n);
    return parseTs(v.as<const char *>());
  }
  if (v.is<double>()) {
    double d = v.as<double>();
    if (raw) snprintf(raw, n, "%.0f", d);
    return (time_t)(d > 1e11 ? d / 1000 : d);
  }
  return 0;
}

// Takes a condition report (JSON) and updates the face. Only a change of condition, mood or issues counts as news
// (animation and sound); publishers may repeat the same condition every few seconds. A report with the same timestamp
// as the current one (the broker re-sends the retained message on every reconnect) also keeps its arrival time.
static void onPlantMessage(const char *json, bool test = false) {
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, json);
  if (err) {
    Serial.printf("bad plant report (%s): %s\n", err.c_str(), json);
    return;
  }
  Report r = {};
  r.epoch = tsValue(doc["ts"], r.ts, sizeof(r.ts));
  r.sampleEpoch = tsValue(doc["sample_ts"], nullptr, 0);
  if (!r.sampleEpoch) r.sampleEpoch = r.epoch;
  r.freshS = doc["freshness_timeout_s"] | 0L;
  strlcpy(r.mode, doc["mode"] | "", sizeof(r.mode));
  const char *ds = doc["data_status"] | "";
  for (JsonVariant v : doc["invalid_fields"].as<JsonArray>()) {
    const char *s = v.as<const char *>();
    if (!s || (!strcmp(ds, "uncalibrated") && !strcmp(s, "soil"))) continue;
    if (r.invalid[0]) strlcat(r.invalid, ", ", sizeof(r.invalid));
    strlcat(r.invalid, s, sizeof(r.invalid));
  }
  strlcpy(r.state, doc["state"] | "", sizeof(r.state));
  strlcpy(r.reason, doc["reason"] | "", sizeof(r.reason));
  for (JsonVariant v : doc["issues"].as<JsonArray>()) {
    const char *s = v.as<const char *>();
    if (s && r.nIssues < MAX_ISSUES) strlcpy(r.issues[r.nIssues++], s, sizeof(r.issues[0]));
  }

  // condition: the state, else the first issue that names one
  const CondInfo *ci = findCond(r.state);
  for (int i = 0; i < r.nIssues && (!ci || ci->cond == CND_NONE); i++) {
    const CondInfo *c = findCond(r.issues[i]);
    if (c && c->cond != CND_NONE) ci = c;
  }
  r.cond = ci ? ci->cond : r.nIssues ? CND_NONE : CND_HAPPY;
  if (doc["valid"].is<bool>() && !doc["valid"].as<bool>()) r.cond = CND_INVALID;
  if (!strcmp(ds, "stale")) r.cond = CND_STALE;
  else if (!strcmp(ds, "invalid")) r.cond = CND_INVALID;
  if (r.cond != CND_STALE && (doc["watering"]["pump_on"] | false)) r.cond = CND_WATERING;  // the pump running wins: it is what is happening

  const char *m = doc["mood"] | "";
  if (!strcmp(m, "happy")) r.mood = HAPPY;
  else if (!strcmp(m, "regular") || !strcmp(m, "ok")) r.mood = REGULAR;
  else if (!strcmp(m, "sad")) r.mood = SAD;
  else if (r.cond == CND_HAPPY || r.cond == CND_WATERING) r.mood = HAPPY;
  else if (r.cond >= CND_OFFLINE) r.mood = REGULAR;  // offline, invalid, unknown, stale
  else r.mood = r.nIssues <= 1 ? REGULAR : SAD;

  r.rxMs = millis();
  r.test = test;
  if (haveReport && r.ts[0] && !strcmp(r.ts, rep.ts)) r.rxMs = rep.rxMs;
  bool same = haveReport && r.cond == rep.cond && r.mood == rep.mood && !strcmp(r.state, rep.state) && r.nIssues == rep.nIssues &&
              !memcmp(r.issues, rep.issues, sizeof(r.issues));
  rep = r;
  haveReport = true;
  if (same) return;
  Serial.printf("report: mood=%s cond=%d state=%s issues=%d ts=%s\n", MOOD_NAME[r.mood], r.cond, r.state, r.nIssues, r.ts);
  surprise = 1;
  play(r.cond == CND_WATERING ? SND_CHIRP : r.mood == HAPPY ? SND_HAPPY : r.mood == REGULAR ? SND_OK : SND_SAD);
}

// "low_light" -> "Low light"
static void prettyName(const char *s, char *out, size_t n) {
  size_t i = 0;
  for (; s[i] && i < n - 1; i++) out[i] = s[i] == '_' ? ' ' : s[i];
  out[i] = 0;
  if (out[0] >= 'a' && out[0] <= 'z') out[0] -= 32;
}

static const CondInfo *condInfo(Cond c) {
  for (auto &ci : CONDS)
    if (ci.cond == c) return &ci;
  return nullptr;
}

// Card title: the condition's label (it may come from data_status or the pump, not the state), else the state as sent.
static void stateTitle(char *out, size_t n) {
  const CondInfo *ci = findCond(rep.state);
  if (!ci || ci->cond != rep.cond) ci = condInfo(rep.cond);
  if (ci) strlcpy(out, ci->label, n);
  else if (rep.state[0]) prettyName(rep.state, out, n);
  else strlcpy(out, rep.cond == CND_HAPPY ? "Happy" : "Unknown", n);
}

static void formatTs(char *out, size_t n) {  // when the sensors were read
  static const char *MON[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
  if (rep.sampleEpoch) {
    struct tm t;
    localtime_r(&rep.sampleEpoch, &t);
    snprintf(out, n, "Measured %s %d, %d · %02d:%02d:%02d", MON[t.tm_mon], t.tm_mday, t.tm_year + 1900, t.tm_hour, t.tm_min, t.tm_sec);
  } else {
    strlcpy(out, rep.ts[0] ? rep.ts : "no timestamp", n);
  }
}

static void formatAgo(long s, char *out, size_t n) {
  if (s < 5) strlcpy(out, "just now", n);
  else if (s < 60) snprintf(out, n, "%ld s ago", s);
  else if (s < 3600) snprintf(out, n, "%ld min ago", s / 60);
  else if (s < 172800) snprintf(out, n, "%ld h ago", s / 3600);
  else snprintf(out, n, "%ld days ago", s / 86400);
}

// ---------------------------------------------------------------- look: every visual knob, blended toward a target
static const Look MOOD_LOOK[3] = {
  // smile open wave droop brow blush sleep  health stemA leafMid spread len  bud   gray dim
  { 1.0f, 1.0f, 0, 0.00f, 0, 1.00f, 0, 1.00f, 0.00f, 0.00f, 0.85f, 1.00f, 1.0f, 0, 1 },   // happy
  { 0.25f, 0.0f, 0, 0.15f, 0, 0.35f, 0, 0.55f, 0.30f, 0.30f, 1.45f, 0.92f, 0.3f, 0, 1 },  // regular
  { -0.8f, 0.0f, 0, 0.55f, 1, 0.00f, 0, 0.00f, 1.90f, 3.14f, 0.45f, 0.85f, 0.0f, 0, 1 },  // sad
};
static Look cur = MOOD_LOOK[HAPPY];

// True when the face shows the plant's condition (not a connection problem or old data).
static bool showCond(Cond c) {
  return haveReport && rep.cond == c && conn == C_ONLINE;
}

static Look targetLook() {
  Look t = MOOD_LOOK[haveReport ? rep.mood : REGULAR];
  if (haveReport && conn == C_ONLINE) switch (rep.cond) {
      case CND_THIRSTY:  // dry, pale soil; tongue out
        t.dry = 1;
        t.health = min(t.health, 0.3f);
        t.droop += 0.15f;
        t.smile = min(t.smile, -0.2f);
        t.open = 0.45f;
        break;
      case CND_TOO_WET:  // dark soil and a puddle; queasy wobbly mouth
        t.wet = 1;
        t.health = min(t.health, 0.5f);
        t.smile = min(t.smile, 0.0f);
        t.open = 0;
        t.wave = 0.7f;
        t.blush = 0;
        break;
      case CND_LOW_LIGHT:  // dim scene, heavy eyelids
        t.dim = 0.62f;
        t.sleep = 0.45f;
        t.smile *= 0.5f;
        t.open = 0;
        break;
      case CND_TOO_HOT:  // warm tint, flushed, panting, sweating (drawFace)
        t.heat = 1;
        t.blush = 1;
        t.smile = min(t.smile, 0.1f);
        t.open = 0.55f;
        break;
      case CND_TOO_COLD:  // blue tint, shivering (prepareFrame), chattering mouth
        t.chill = 1;
        t.blush = 0;
        t.brow = max(t.brow, 0.5f);
        t.smile = min(t.smile, 0.0f);
        t.open = 0;
        t.wave = 0.8f;
        break;
      case CND_WATERING:  // delighted, looking up at the watering can (drawOverlay)
        t.smile = 1;
        t.open = 0.8f;
        t.brow = 0;
        t.blush = 1;
        break;
      case CND_RESERVOIR:  // worried
        t.brow = 0.8f;
        t.smile = min(t.smile, -0.3f);
        t.open = 0;
        break;
      case CND_OFFLINE:  // the sensor is silent: asleep, like old data
      case CND_STALE:
        t.gray = 0.4f;
        t.dim = 0.75f;
        t.sleep = 1;
        t.open = 0;
        t.smile = 0.3f;
        t.brow = 0;
        break;
      case CND_INVALID:  // confused
      case CND_UNKNOWN:
        t.gray = 0.3f;
        t.brow = 0.4f;
        t.smile = 0;
        t.open = 0;
        t.wave = 0.3f;
        break;
      default: break;
    }
  switch (conn) {
    case C_WIFI_CONNECTING:
    case C_MQTT_CONNECTING:  // waiting: washed out, calmer expression
      t.gray = 0.6f;
      t.smile *= 0.4f;
      t.open *= 0.3f;
      break;
    case C_NO_WIFI:
    case C_NO_BROKER:  // lost: gray, worried, wobbly mouth
      t.gray = 0.85f;
      t.smile = 0;
      t.open = 0;
      t.wave = 1;
      t.blush = 0;
      t.brow = 0.6f;
      break;
    case C_STALE:  // nothing new for a while: asleep
      t.gray = 0.4f;
      t.dim = 0.75f;
      t.sleep = 1;
      t.open = 0;
      t.smile = 0.3f;
      t.brow = 0;
      break;
    default: break;
  }
  return t;
}

// Scene color with the global grading applied: warm (heat), cool (chill), wash-out (gray) and dimming.
static uint16_t tint(float r, float g, float b) {
  float h = cur.heat, c = cur.chill;
  r *= 1 + 0.22f * h - 0.25f * c;
  g *= 1 - 0.06f * h + 0.02f * c;
  b *= 1 - 0.30f * h + 0.35f * c;
  float l = 0.30f * r + 0.59f * g + 0.11f * b, k = cur.gray, d = cur.dim;
  r = (r + (l - r) * k) * d;
  g = (g + (l - g) * k) * d;
  b = (b + (l - b) * k) * d;
  return RGB565((uint8_t)constrain(r, 0, 255), (uint8_t)constrain(g, 0, 255), (uint8_t)constrain(b, 0, 255));
}

static uint16_t healthTone(float h, RGBf sad, RGBf mid, RGBf happy, float k = 1) {
  RGBf a = h < 0.5f ? sad : mid, b = h < 0.5f ? mid : happy;
  float t = h < 0.5f ? h * 2 : (h - 0.5f) * 2;
  return tint((a.r + (b.r - a.r) * t) * k, (a.g + (b.g - a.g) * t) * k, (a.b + (b.b - a.b) * t) * k);
}


// ---------------------------------------------------------------- scene
#define CX 184
#define RIM_Y 200   // center line of the pot opening
#define RIM_B 240   // bottom of the rim band
#define POT_B 436   // bottom of the pot
#define EYE_Y 300
#define EYE_DX 60
#define MOUTH_Y 362
#define FACE_TOP 244  // brows, eyes, blush, mouth and tear all live in rows FACE_TOP..FACE_BOT
#define FACE_BOT 412

// Values computed once per frame and shared by every band.
struct FrameInfo {
  float t;
  uint32_t ms;
  float openL, openR, lookX, lookY;
  float tipX, tipY, stemA, flutter, curl, leafLen;
  float plantBottom, plantLeft, plantRight;
  float faceDX;  // horizontal face offset: shivering when cold
  uint16_t stem, leafLight, leafDark, leafRib;
};
static FrameInfo fr;
static uint16_t bodyRow[W], rimRow[W];  // horizontally shaded pot colors for this frame

static void shadeRow(uint16_t *row, float r, float g, float b, int halfW) {
  for (int x = CX - halfW; x <= CX + halfW; x++) {
    float u = (x - CX) / (float)halfW;
    float s = 1.08f - 0.30f * u * u - 0.12f * u;  // lit from the upper left
    row[x] = tint(r * s, g * s, b * s);
  }
}

static void prepareFrame(uint32_t ms, float openL, float openR, float lookX, float lookY) {
  fr.t = ms / 1000.0f;
  fr.ms = ms;
  fr.openL = openL;
  fr.openR = openR;
  fr.lookX = lookX;
  fr.lookY = lookY;
  shadeRow(rimRow, 222, 122, 80, 150);
  shadeRow(bodyRow, 200, 100, 62, 130);

  float h = cur.health, life = 0.4f + 0.6f * h;  // a happy plant sways more
  fr.stemA = cur.stemA + sinf(fr.t * 1.2f) * 0.05f * life;
  fr.tipX = CX + 52 * sinf(fr.stemA);
  fr.tipY = RIM_Y + 2 - 60 - 52 * cosf(fr.stemA);
  fr.flutter = sinf(fr.t * 1.7f) * 0.07f * life;
  fr.curl = 0.12f + 0.25f * (1 - h);
  fr.leafLen = 72 * cur.leafLen;
  RGBf lS = { 150, 120, 50 }, lM = { 165, 195, 60 }, lH = { 70, 210, 90 };
  fr.stem = healthTone(h, { 125, 110, 55 }, { 120, 170, 70 }, { 80, 170, 75 });
  fr.leafLight = healthTone(h, lS, lM, lH);
  fr.leafDark = healthTone(h, lS, lM, lH, 0.75f);
  fr.leafRib = healthTone(h, lS, lM, lH, 1.25f);
  float lowest = RIM_Y + 8, left = min(fr.tipX, (float)CX) - 24, right = max(fr.tipX, (float)CX) + 24;
  for (int s = -1; s <= 1; s += 2) {
    float phi = cur.leafMid + s * cur.leafSpread;
    lowest = max(lowest, fr.tipY + (-cosf(phi) + fr.curl) * fr.leafLen + 20);
    left = min(left, fr.tipX + sinf(phi) * fr.leafLen - 24);
    right = max(right, fr.tipX + sinf(phi) * fr.leafLen + 24);
  }
  fr.plantBottom = lowest;
  fr.plantLeft = left;
  fr.plantRight = right;
  fr.faceDX = cur.chill > 0.05f ? cur.chill * 2.5f * sinf(fr.t * 47) * (0.6f + 0.4f * sinf(fr.t * 3.1f)) : 0;
}

static void drawPot() {
  if (!rowsHit(RIM_Y - 16, H)) return;
  if (cur.wet > 0.02f) {  // puddle around the base
    float rx = 40 + 140 * cur.wet;
    fillEllipse(CX, POT_B + 1, rx, 11, tint(55, 105, 175));
    fillEllipse(CX - rx * 0.45f, POT_B + 3, rx * 0.22f, 2.5f, tint(150, 195, 240));
  }
  for (int y = max(RIM_B, T.y0); y < min(POT_B, T.y1); y++) {
    float hw = 128 - (y - RIM_B) * 24.0f / (POT_B - RIM_B);
    float dy = y + 0.5f - (POT_B - 22);
    if (dy > 0) hw -= 22 - sqrtf(max(0.0f, 22 * 22 - dy * dy));
    float xl = CX - hw, xr = CX + hw;
    int il = (int)xl, ir = (int)xr;
    if (ir <= il) continue;
    uint16_t *row = T.buf + y * W;
    memcpy(row + il + 1, bodyRow + il + 1, (ir - il - 1) * 2);
    row[il] = blend565(row[il], bodyRow[il], (uint8_t)((il + 1 - xl) * 255));
    row[ir] = blend565(row[ir], bodyRow[ir], (uint8_t)((xr - ir) * 255));
    if (y < RIM_B + 10)  // shadow under the rim
      for (int x = il; x <= ir; x++) row[x] = blend565(row[x], 0, (RIM_B + 10 - y) * 14);
  }
  for (int y = max(RIM_Y, T.y0); y < min(RIM_B, T.y1); y++) {
    float d = y + 0.5f - (RIM_B - 8);
    float in = d > 0 ? 8 - sqrtf(max(0.0f, 64 - d * d)) : 0;
    float xl = CX - 150 + in, xr = CX + 150 - in;
    int il = (int)xl, ir = (int)xr;
    uint16_t *row = T.buf + y * W;
    memcpy(row + il + 1, rimRow + il + 1, (ir - il - 1) * 2);
    row[il] = blend565(row[il], rimRow[il], (uint8_t)((il + 1 - xl) * 255));
    if (xr > ir) row[ir] = blend565(row[ir], rimRow[ir], (uint8_t)((xr - ir) * 255));
  }
  fillEllipse(CX, RIM_Y, 150, 16, tint(236, 142, 98));  // lip
  // soil: pale when dry, dark when soaked
  float wt = cur.wet, dr = cur.dry * (1 - wt);
  float sr = 62 + 88 * dr - 30 * wt, sg = 40 + 72 * dr - 20 * wt, sb = 27 + 45 * dr - 12 * wt;
  fillEllipse(CX, RIM_Y + 2, 134, 11, tint(sr, sg, sb));
  fillEllipse(CX, RIM_Y - 1, 128, 7, tint(sr * 0.7f, sg * 0.7f, sb * 0.72f));  // back of the opening, in shade
  if (dr > 0.3f) {  // cracks
    uint16_t c = tint(sr * 0.55f, sg * 0.55f, sb * 0.55f);
    hairline(CX - 70, RIM_Y + 4, CX - 52, RIM_Y + 8, c);
    hairline(CX - 52, RIM_Y + 8, CX - 40, RIM_Y + 6, c);
    hairline(CX + 30, RIM_Y + 3, CX + 46, RIM_Y + 9, c);
    hairline(CX + 46, RIM_Y + 9, CX + 64, RIM_Y + 7, c);
    hairline(CX + 92, RIM_Y + 2, CX + 104, RIM_Y + 6, c);
  }
  if (wt > 0.3f) {  // glossy wet sheen
    fillEllipse(CX - 40, RIM_Y + 4, 34, 2.5f, tint(sr + 70, sg + 75, sb + 90));
    fillEllipse(CX + 58, RIM_Y + 6, 18, 2, tint(sr + 60, sg + 65, sb + 80));
  }
}

static void drawLeaf(float px, float py, float phi, float len, float wid, float curl) {
  if (!rowsHit(py - len - wid, py + len * (1 + curl) + wid)) return;
  const int N = 10;
  float dx = sinf(phi), dy = -cosf(phi), nx = cosf(phi), ny = sinf(phi);  // n points to the leaf's right
  float cx[N + 1], cy[N + 1], lx[N + 1], ly[N + 1], rx[N + 1], ry[N + 1];
  for (int i = 0; i <= N; i++) {
    float t = (float)i / N;
    float w = wid * 0.5f * powf(max(0.0f, sinf(PI * t)), 0.8f) * (1 - 0.25f * t);
    float x = px + dx * len * t, y = py + dy * len * t + curl * len * t * t;
    cx[i] = x; cy[i] = y;
    lx[i] = x - nx * w; ly[i] = y - ny * w;
    rx[i] = x + nx * w; ry[i] = y + ny * w;
  }
  for (int i = 0; i < N; i++) {
    fillTriangle(lx[i], ly[i], lx[i + 1], ly[i + 1], cx[i + 1], cy[i + 1], fr.leafLight);
    fillTriangle(lx[i], ly[i], cx[i], cy[i], cx[i + 1], cy[i + 1], fr.leafLight);
    fillTriangle(rx[i], ry[i], rx[i + 1], ry[i + 1], cx[i + 1], cy[i + 1], fr.leafDark);
    fillTriangle(rx[i], ry[i], cx[i], cy[i], cx[i + 1], cy[i + 1], fr.leafDark);
  }
  for (int i = 0; i < N - 2; i++) hairline(cx[i], cy[i], cx[i + 1], cy[i + 1], fr.leafRib);
}

static void drawPlant() {
  if (!rowsHit(HUD_H, fr.plantBottom)) return;
  float bx = CX, by = RIM_Y + 2, c1x = CX, c1y = by - 60;
  for (int i = 0; i <= 24; i++) {  // quadratic Bezier, thinning toward the tip
    float s = i / 24.0f, u = 1 - s;
    fillCircle(u * u * bx + 2 * u * s * c1x + s * s * fr.tipX, u * u * by + 2 * u * s * c1y + s * s * fr.tipY, 6 - 2.5f * s, fr.stem);
  }
  if (cur.bud > 0.05f) drawLeaf(fr.tipX, fr.tipY, fr.stemA + fr.flutter * 0.5f, 34 * cur.bud, 18 * cur.bud, 0.05f);
  drawLeaf(fr.tipX, fr.tipY, cur.leafMid - cur.leafSpread + fr.flutter, fr.leafLen, 34, fr.curl);
  drawLeaf(fr.tipX, fr.tipY, cur.leafMid + cur.leafSpread - fr.flutter, fr.leafLen, 34, fr.curl);
}

static void drawEye(int cx, int side, float open) {
  float rx = 30 * (1 + 0.12f * surprise), ry = 36 * (1 + 0.15f * surprise);
  if (!rowsHit(EYE_Y - ry - 2, EYE_Y + ry + 14)) return;
  uint16_t line = tint(70, 32, 22);
  if (open < 0.1f) {  // closed: a soft downward curve
    for (int i = -26; i <= 26; i += 2) {
      float u = i / 26.0f;
      fillCircle(cx + i, EYE_Y + 4 + 9 * (1 - u * u), 3, line);
    }
    return;
  }
  float minR = min(rx, ry), irx = 1 / rx, iry = 1 / ry;
  float pcx = cx + fr.lookX * 11, pcy = EYE_Y + 4 + fr.lookY * 10;
  float lidBase = EYE_Y - ry + 2 * ry * (1 - open), droopK = cur.droop * ry;
  uint16_t white = RGB565(246, 244, 238), pupil = RGB565(40, 28, 26);
  int ya = max(EYE_Y - (int)ry - 1, T.y0), yb = min(EYE_Y + (int)ry + 1, T.y1 - 1);
  for (int y = ya; y <= yb; y++) {
    float dy = (y - EYE_Y) * iry, dy2 = dy * dy;
    if (dy2 >= 1.1f) continue;
    int hw = (int)(rx * sqrtf(max(0.0f, 1 - dy2))) + 2;
    float py = y - pcy, h1y = py + 7, h2y = py - 6;
    uint16_t *row = T.buf + y * W;
    for (int x = cx - hw; x <= cx + hw; x++) {
      float dx = (x - cx) * irx, d2 = dx * dx + dy2;
      float edge = d2 < 0.7f ? 99 : (1 - sqrtf(d2)) * minR;  // ~px inside the outline
      if (edge < -0.5f) continue;
      float tOut = constrain(0.5f + 0.5f * side * (x - cx) * irx, 0.0f, 1.0f);
      float below = y - (lidBase + droopK * (0.2f + 0.6f * tOut));
      if (below < -0.5f) continue;
      float cov = min(constrain(edge + 0.5f, 0.0f, 1.0f), constrain(below + 0.5f, 0.0f, 1.0f));
      uint16_t c;
      if (edge < 2.5f || below < 2.5f) c = line;
      else {
        float px = x - pcx, h1x = px + 6, h2x = px - 5;
        if (h1x * h1x + h1y * h1y < 30 || h2x * h2x + h2y * h2y < 5) c = white;  // catchlights
        else if (px * px + py * py < 256) c = pupil;
        else c = white;
      }
      row[x] = cov >= 1 ? c : blend565(row[x], c, (uint8_t)(cov * 255));
    }
  }
}

static void drawMouth(int mx) {
  if (!rowsHit(MOUTH_Y - 20, MOUTH_Y + 46)) return;
  float s = cur.smile, o = cur.open, wv = cur.wave;
  int mw = 34 + (int)(10 * max(0.0f, s));
  uint16_t mc = tint(70, 24, 20), tc = tint(235, 105, 115);
  float tongueY = MOUTH_Y + 6 + o * 22, tongueRY = max(1.0f, o * 9);
  for (int x = -mw; x <= mw; x++) {
    float u = x / (float)mw, q = 1 - u * u;
    float top = MOUTH_Y + s * 14 * q - s * 7 + wv * 4 * sinf(u * 3 * PI + fr.t * 4);
    float bot = top + 5 + o * 32 * sqrtf(q);
    int y0 = (int)floorf(top), y1 = (int)floorf(bot);
    for (int y = max(y0, T.y0); y <= min(y1, T.y1 - 1); y++) {
      float cov = 1;
      if (y == y0) cov = 1 - (top - y0);
      if (y == y1) cov = bot - y1;
      float tdx = x / (mw * 0.45f), tdy = (y - tongueY) / tongueRY;
      uint16_t c = (o > 0.25f && tdx * tdx + tdy * tdy < 1) ? tc : mc;
      uint16_t &p = T.buf[y * W + mx + x];
      p = blend565(p, c, (uint8_t)(constrain(cov, 0.0f, 1.0f) * 255));
    }
  }
}

static bool tearActive() {
  return haveReport && rep.mood == SAD && conn == C_ONLINE && cur.health < 0.2f;
}

static bool sweatActive() {
  return showCond(CND_TOO_HOT) && cur.heat > 0.5f;
}

// A drop sliding down from (x, y0), looping every period ms; shaped like a tear, colored with c over the pot.
static void drawDrop(int x, int y0, float fall, uint32_t period, uint32_t offset, uint16_t c0) {
  float p = ((fr.ms + offset) % period) / (float)period;
  if (p >= 0.85f) return;
  int y = y0 + (int)(p * p * fall);
  float a = p < 0.1f ? p / 0.1f : p > 0.7f ? (0.85f - p) / 0.15f : 1;
  uint16_t c = blend565(bodyRow[x], c0, (uint8_t)(a * 255));
  fillCircle(x, y, 6, c);
  fillTriangle(x - 5.5f, y - 1, x + 5.5f, y - 1, x, y - 13, c);
  fillCircle(x - 2, y - 1, 2, blend565(c, RGB565_WHITE, 150));
}

static void drawFace() {
  if (!rowsHit(FACE_TOP, FACE_BOT)) return;
  int fx = CX + (int)lroundf(fr.faceDX);
  if (cur.blush > 0.03f) {
    uint16_t pink = tint(245, 120, 120);
    fillEllipse(fx - 98, 346, 20, 10, blend565(bodyRow[fx - 98], pink, (uint8_t)(cur.blush * 190)));
    fillEllipse(fx + 98, 346, 20, 10, blend565(bodyRow[fx + 98], pink, (uint8_t)(cur.blush * 190)));
  }
  uint16_t brow = tint(95, 45, 30);
  float br = 4 * cur.brow, lift = 12 * cur.brow;  // inner ends rise: worried
  thickLine(fx - 32, 262 - lift, fx - 86, 262, br, brow);
  thickLine(fx + 32, 262 - lift, fx + 86, 262, br, brow);
  drawEye(fx - EYE_DX, -1, fr.openL);
  drawEye(fx + EYE_DX, 1, fr.openR);
  drawMouth(fx);
  if (tearActive()) drawDrop(fx - EYE_DX - 20, EYE_Y + 24, 80, 2600, 0, RGB565(120, 190, 255));  // a tear rolls down
  if (sweatActive()) {  // sweat beads at the temples
    drawDrop(fx + EYE_DX + 44, EYE_Y - 34, 70, 2100, 0, RGB565(170, 220, 255));
    drawDrop(fx - EYE_DX - 46, EYE_Y - 30, 60, 2900, 1300, RGB565(170, 220, 255));
  }
}

// Condition glyphs; s scales them (1 for the card rows, ~2.3 in the thought bubble), bg is the color behind them.
static void drawIcon(Icon ic, float cx, float cy, uint16_t c, float s = 1, uint16_t bg = 0) {
  switch (ic) {
    case ICON_DROP:
      fillCircle(cx, cy + 3 * s, 7 * s, c);
      fillTriangle(cx - 6.5f * s, cy + 1 * s, cx + 6.5f * s, cy + 1 * s, cx, cy - 11 * s, c);
      break;
    case ICON_SUN:
      fillCircle(cx, cy, 5 * s, c);
      for (int i = 0; i < 8; i++) {
        float a = i * PI / 4, ca = cosf(a), sa = sinf(a);
        thickLine(cx + 8 * s * ca, cy + 8 * s * sa, cx + 11 * s * ca, cy + 11 * s * sa, 1.2f * s, c);
      }
      break;
    case ICON_THERMO:
      fillRoundRect(cx - 3 * s, cy - 11 * s, 7 * s, 16 * s, 3 * s, c);
      fillCircle(cx + 0.5f * s, cy + 6 * s, 6 * s, c);
      break;
    case ICON_SNOW:
      for (int i = 0; i < 6; i++) {
        float a = i * PI / 3, ca = cosf(a), sa = sinf(a);
        thickLine(cx, cy, cx + 11 * s * ca, cy + 11 * s * sa, 1.2f * s, c);
        fillCircle(cx + 11 * s * ca, cy + 11 * s * sa, 1.8f * s, c);
      }
      break;
    case ICON_MOON:
      fillCircle(cx, cy, 10 * s, c);
      fillCircle(cx + 5 * s, cy - 4 * s, 8.5f * s, bg);
      break;
    case ICON_TANK:  // almost empty container
      fillRoundRect(cx - 8 * s, cy - 11 * s, 16 * s, 22 * s, 3 * s, c);
      fillRoundRect(cx - 6 * s, cy - 9 * s, 12 * s, 18 * s, 2 * s, bg);
      fillRoundRect(cx - 6 * s, cy + 5 * s, 12 * s, 4 * s, 1, c);
      break;
    case ICON_PLUG:  // unplugged
      fillRoundRect(cx - 7 * s, cy - 4 * s, 14 * s, 10 * s, 3 * s, c);
      fillRoundRect(cx - 4.5f * s, cy - 11 * s, 2.5f * s, 7 * s, 1, c);
      fillRoundRect(cx + 2 * s, cy - 11 * s, 2.5f * s, 7 * s, 1, c);
      thickLine(cx, cy + 6 * s, cx, cy + 11 * s, 1.4f * s, c);
      break;
    case ICON_QUESTION:
      drawTextCentered(s > 1.5f ? F_TITLE : F_BOLD, cx, cy + (s > 1.5f ? 12 : 7), "?", c);
      break;
    default: fillCircle(cx, cy, 6 * s, c); break;
  }
}

// Anything drawn by drawOverlay this frame.
static bool overlayActive() {
  return conn != C_ONLINE || (haveReport && rep.cond != CND_HAPPY && rep.cond != CND_NONE);
}

// Watering can at the top right, pouring drops onto the soil.
static void drawWateringCan() {
  float bob = 3 * sinf(fr.t * 2.2f);
  uint16_t body = RGB565(120, 170, 215), dark = RGB565(80, 120, 165), water = RGB565(110, 195, 255);
  thickLine(284, 100 + bob, 252, 118 + bob, 4, dark);  // spout
  fillCircle(250, 120 + bob, 7, dark);                  // rose
  fillRoundRect(278, 80 + bob, 52, 40, 9, body);
  fillRoundRect(282, 84 + bob, 44, 6, 3, RGB565(170, 210, 240));  // highlight
  for (int i = 0; i <= 10; i++) {  // handle
    float a = PI * i / 10;
    fillCircle(330 + 12 * sinf(a), 100 + bob - 14 * cosf(a), 3, dark);
  }
  for (int i = 0; i < 6; i++) {
    float p = fmodf(fr.t * 1.4f + i / 6.0f, 1);
    float x = 246 - 22 * p + (i % 3 - 1) * 4, y = 128 + bob * (1 - p) + (RIM_Y - 6 - 128) * p * p;
    fillCircle(x, y, 3.2f, water);
    fillTriangle(x - 3, y - 0.5f, x + 3, y - 0.5f, x, y - 8, water);
  }
}

// Thought bubble, floating z's or watering can that explain the face. Stays within rows 56..RIM_Y+6, columns 200..340.
static void drawOverlay() {
  if (!overlayActive() || !rowsHit(56, RIM_Y + 6)) return;
  if (conn == C_STALE || showCond(CND_OFFLINE) || showCond(CND_STALE)) {
    for (int i = 0; i < 3; i++) {
      float ph = fmodf(fr.t * 0.45f + i / 3.0f, 1);
      uint16_t c = blend565(0, RGB565(170, 190, 255), (uint8_t)(sinf(ph * PI) * 255));
      drawText(i == 1 ? F_TITLE : F_BOLD, 246 + (int)(ph * 60), 176 - (int)(ph * 100), i == 1 ? "Z" : "z", c);
    }
    return;
  }
  if (showCond(CND_WATERING)) {
    drawWateringCan();
    return;
  }
  float bx = 296, by = 104 + 3 * sinf(fr.t * 2);
  uint16_t fill = RGB565(44, 48, 66), ink = RGB565(225, 228, 240);
  fillCircle(bx, by, 34, fill);
  fillCircle(262, 146, 8, fill);
  fillCircle(248, 164, 5, fill);
  if (conn == C_NO_WIFI || conn == C_NO_BROKER) {
    drawTextCentered(F_TITLE, bx, by + 12, "?", RGB565(255, 120, 100));
  } else if (conn != C_ONLINE) {
    for (int i = 0; i < 3; i++) {
      float a = 0.35f + 0.65f * max(0.0f, sinf(fr.t * 5 - i * 0.9f));
      fillCircle(bx - 16 + i * 16, by, 5, blend565(fill, ink, (uint8_t)(a * 255)));
    }
  } else if (const CondInfo *ci = condInfo(rep.cond)) {
    drawIcon(ci->icon, bx, by, RGB565(ci->r, ci->g, ci->b), 2.3f, fill);
  }
}

// ---------------------------------------------------------------- status bar and details card
static void drawGear(int cx, int cy, uint16_t c) {
  for (int i = 0; i < 8; i++) fillCircle(cx + 8 * cosf(i * PI / 4), cy + 8 * sinf(i * PI / 4), 2.5f, c);
  fillCircle(cx, cy, 7, c);
  fillCircle(cx, cy, 3, 0);
}

static void drawStatusBar(uint32_t ms) {
  targetBand(0, HUD_H);
  memset(patch, 0, HUD_H * W * 2);
  uint16_t c = connColor(conn);
  if (conn == C_WIFI_CONNECTING || conn == C_MQTT_CONNECTING) c = blend565(0, c, (uint8_t)(140 + 115 * sinf(ms * 0.008f)));
  fillCircle(18, 20, 6, c);
  drawText(F_SMALL, 32, 26, connText(), RGB565(200, 202, 215));
  drawGear(W - 104, 20, RGB565(140, 140, 160));
  drawBatteryIcon(W - 82, 12, 30, 16);
  if (batt.present) {
    char buf[8];
    snprintf(buf, sizeof(buf), "%d%%", batt.pct);
    drawText(F_SMALL, W - 44, 26, buf, battColor());
  }
  fillRect(0, HUD_H - 1, W, 1, RGB565(28, 30, 42));
  panel->draw16bitRGBBitmap(0, 0, patch, W, HUD_H);
}

#define CARD_TOP 52
#define CARD_X0 14
#define CARD_X1 354
#define CARD_H (H - 8 - CARD_TOP)
static float cardP = 0;  // 0 hidden .. 1 fully open
static int cardTgt = 0;

static int cardTop() {
  return H - (int)(cardP * (H - CARD_TOP) + 0.5f);
}

static void drawCard() {
  if (!haveReport || cardP < 0.005f) return;
  // dim the face behind the card
  for (int y = max(HUD_H, T.y0); y < T.y1; y++)
    for (uint16_t *p = T.buf + y * W, *e = p + W; p < e; p++) *p = cardP > 0.6f ? (*p >> 2) & 0x39E7 : (*p >> 1) & 0x7BEF;
  int top = cardTop();
  if (!rowsHit(top, top + CARD_H)) return;
  uint16_t mc = moodColor(rep.mood), bg = RGB565(16, 18, 28), dim = RGB565(140, 145, 165), text = RGB565(235, 236, 242);
  fillRoundRect(CARD_X0, top, CARD_X1 - CARD_X0, CARD_H, 22, mc);
  fillRoundRect(CARD_X0 + 1, top + 1, CARD_X1 - CARD_X0 - 2, CARD_H - 2, 21, blend565(mc, bg, 140));
  fillRoundRect(CARD_X0 + 2, top + 2, CARD_X1 - CARD_X0 - 4, CARD_H - 4, 20, bg);
  int x = CARD_X0 + 20, right = CARD_X1 - 20;
  char buf[64];

  // mood pill and age
  int pw = textWidth(F_BOLD, MOOD_NAME[rep.mood]) + 26;
  fillRoundRect(x, top + 18, pw, 30, 15, mc);
  drawText(F_BOLD, x + 13, top + 39, MOOD_NAME[rep.mood], RGB565(12, 14, 22));
  formatAgo(sampleAgeS(), buf, sizeof(buf));
  drawText(F_SMALL, right - textWidth(F_SMALL, buf), top + 38, buf, dim);

  // state and timestamp
  stateTitle(buf, sizeof(buf));
  drawText(F_TITLE, x, top + 92, buf, text);
  formatTs(buf, sizeof(buf));
  drawText(F_SMALL, x, top + 118, buf, dim);
  fillRect(x, top + 134, right - x, 1, RGB565(44, 48, 66));

  // issues
  drawText(F_SMALL, x, top + 160, "ISSUES", RGB565(110, 115, 140));
  int iy = top + 172;
  int rows = 0;
  if (rep.invalid[0]) {  // fields the backend flagged as invalid
    uint16_t c = RGB565(255, 190, 60);
    fillRoundRect(x, iy, right - x, 28, 14, blend565(bg, c, 40));
    drawIcon(ICON_QUESTION, x + 16, iy + 14, c, 1, blend565(bg, c, 40));
    snprintf(buf, sizeof(buf), "Invalid: %s", rep.invalid);
    drawText(F_BODY, x + 34, iy + 21, buf, text);
    iy += 34;
    rows++;
  }
  if (rep.nIssues == 0 && !rows) {
    if (rep.cond >= CND_OFFLINE) {  // nothing to judge from: no green check
      fillCircle(x + 10, iy + 14, 10, RGB565(110, 115, 140));
      drawText(F_BODY, x + 32, iy + 21, "None reported", text);
    } else {
      fillCircle(x + 10, iy + 14, 10, RGB565(70, 220, 120));
      thickLine(x + 5, iy + 14, x + 9, iy + 18, 1.4f, bg);
      thickLine(x + 9, iy + 18, x + 15, iy + 9, 1.4f, bg);
      drawText(F_BODY, x + 32, iy + 21, "None, all good", text);
    }
    iy += 34;
  }
  for (int i = 0; i < min(rep.nIssues, 3 - rows); i++, iy += 34) {
    const CondInfo *info = findCond(rep.issues[i]);
    uint16_t c = info ? RGB565(info->r, info->g, info->b) : RGB565(170, 170, 190);
    fillRoundRect(x, iy, right - x, 28, 14, blend565(bg, c, 40));
    drawIcon(info ? info->icon : ICON_DOT, x + 16, iy + 14, c, 1, blend565(bg, c, 40));
    if (info) strlcpy(buf, info->label, sizeof(buf));
    else prettyName(rep.issues[i], buf, sizeof(buf));
    drawText(F_BODY, x + 34, iy + 21, buf, text);
  }

  // reason
  int footY = top + CARD_H - 20;
  if (rep.reason[0] && rowsHit(iy, footY)) {
    drawText(F_SMALL, x, iy + 22, "WHY", RGB565(110, 115, 140));
    drawWrapped(F_BODY, x, iy + 48, right - x, 25, footY - 30, rep.reason, text);
  }

  // connection footer
  fillRect(x, footY - 22, right - x, 1, RGB565(44, 48, 66));
  fillCircle(x + 5, footY - 5, 5, connColor(conn));
  int ex = drawText(F_SMALL, x + 18, footY, connText(), dim);
  if (rep.test) drawText(F_SMALL, ex, footY, " · test report", RGB565(90, 95, 120));
  else if (rep.mode[0] && strcmp(rep.mode, "live")) {
    snprintf(buf, sizeof(buf), " · %s", rep.mode);
    drawText(F_SMALL, ex, footY, buf, RGB565(90, 95, 120));
  }
}

// Renders every band that touches rows [ya, yb) and pushes columns [xa, xb) of it.
static void renderRect(int xa, int ya, int xb, int yb) {
  xa = max(0, xa & ~1);  // the panel wants even coordinates
  xb = min(W, (xb + 1) & ~1);
  int w = xb - xa;
  if (w <= 0) return;
  for (int y = HUD_H; y < H; y += BAND_H) {
    int h = min(BAND_H, H - y);
    if (y + h <= ya || y >= yb) continue;
    targetBand(y, h);
    memset(patch, 0, h * W * 2);
    bool hidden = haveReport && cardP >= 0.005f && y >= cardTop() + 24 && y + h <= cardTop() + CARD_H - 24;
    if (!hidden) {  // rows fully under the card only show its black margins
      drawPot();
      drawPlant();
      drawFace();
      drawOverlay();
    }
    drawCard();
    if (w < W)  // pack the changed columns together; pushing pixels is the slow part
      for (int r = 0; r < h; r++) memmove(patch + r * w, patch + r * W + xa, w * 2);
    panel->draw16bitRGBBitmap(xa, y, patch, w, h);
  }
}

// ---------------------------------------------------------------- touch
// Touch is sampled once per loop: touchDown/tx/ty hold the finger, touchTap marks a new press.
static bool touchDown = false, touchTap = false, touchUp = false;
static int tx = 0, ty = 0;

static void readTouch() {
  bool now = touch->IIC_Read_Device_Value(touch->Arduino_IIC_Touch::Value_Information::TOUCH_FINGER_NUMBER) > 0;
  if (now) {
    tx = touch->IIC_Read_Device_Value(touch->Arduino_IIC_Touch::Value_Information::TOUCH_COORDINATE_X);
    ty = touch->IIC_Read_Device_Value(touch->Arduino_IIC_Touch::Value_Information::TOUCH_COORDINATE_Y);
  }
  touchTap = now && !touchDown;
  touchUp = !now && touchDown;
  touchDown = now;
}

static void pushRows(int y, int h) {
  panel->draw16bitRGBBitmap(0, y, fb + y * W, W, h);
}


// ---------------------------------------------------------------- settings menu (drawn into the PSRAM canvas)
#define SL_X0 34
#define SL_X1 334
#define BRI_Y 206
#define VOL_Y 290
#define SL_H 28
#define BTN_Y 340
#define BTN_W 144
enum AppState { ST_FACE, ST_MENU, ST_SETUP };
static AppState appState = ST_FACE;
static int dragging = 0;  // 0 none, 1 brightness, 2 volume
static bool volChanged = false;
static bool forceRedraw = true;

static void drawSlider(int y, int pct, uint16_t color) {
  fillRect(0, y - 6, W, SL_H + 12, 0);
  fillRoundRect(SL_X0, y, SL_X1 - SL_X0, SL_H, SL_H / 2, RGB565(40, 40, 56));
  int kx = SL_X0 + (SL_X1 - SL_X0) * pct / 100;
  if (kx - SL_X0 > SL_H / 2) fillRoundRect(SL_X0, y, kx - SL_X0, SL_H, SL_H / 2, color);
  fillCircle(constrain(kx, SL_X0 + SL_H / 2, SL_X1 - SL_H / 2), y + SL_H / 2, SL_H / 2 + 4, RGB565_WHITE);
}

static void drawSliderLabel(int y, const char *name, int pct) {
  fillRect(0, y, W, 24, 0);
  drawText(F_BODY, SL_X0, y + 18, name, RGB565(200, 200, 215));
  char buf[8];
  snprintf(buf, sizeof(buf), pct == 0 && y > BRI_Y ? "mute" : "%d%%", pct);
  drawText(F_BOLD, SL_X1 - textWidth(F_BOLD, buf), y + 18, buf, RGB565(200, 200, 215));
}

static void drawBatteryCard() {
  fillRoundRect(SL_X0, 92, SL_X1 - SL_X0, 64, 12, RGB565(18, 20, 32));
  drawBatteryIcon(SL_X0 + 16, 108, 56, 32);
  char buf[32];
  if (batt.present) snprintf(buf, sizeof(buf), "%d%%  ·  %.2f V", batt.pct, batt.mv / 1000.0f);
  else strlcpy(buf, "No battery", sizeof(buf));
  drawText(F_BOLD, SL_X0 + 90, 120, buf, RGB565_WHITE);
  const char *sub = !pmuOk ? "Power chip not found"
                    : batt.charging ? "Charging from USB"
                    : batt.present && batt.usb ? "USB connected, battery full"
                    : batt.present ? "Running on battery"
                    : "Running on USB power";
  drawText(F_SMALL, SL_X0 + 90, 143, sub, RGB565(150, 150, 170));
}

static void drawButton(int x, int y, int w, int h, const char *label, uint16_t color) {
  fillRoundRect(x, y, w, h, 12, color);
  drawTextCentered(F_BOLD, x + w / 2, y + h / 2 + 7, label, RGB565_WHITE);
}

static void drawMenu() {
  targetScreen();
  memset(fb, 0, W * H * 2);
  drawTextCentered(F_TITLE, W / 2, 62, "Settings", RGB565(90, 220, 255));
  drawBatteryCard();
  drawSliderLabel(BRI_Y - 30, "Brightness", brightPct);
  drawSlider(BRI_Y, brightPct, RGB565(255, 210, 90));
  drawSliderLabel(VOL_Y - 30, "Volume", volumePct);
  drawSlider(VOL_Y, volumePct, RGB565(255, 120, 220));
  drawButton(SL_X0, BTN_Y, BTN_W, 44, "WI-FI SETUP", RGB565(50, 80, 150));
  drawButton(SL_X1 - BTN_W, BTN_Y, BTN_W, 44, "BACK", RGB565(30, 150, 80));
  drawNetInfo();
  canvas->flush();
}

static void pushSlider(int labelY, int sliderY) {
  pushRows(labelY & ~1, (sliderY + SL_H + 6) - (labelY & ~1));
}

// Two lines under the buttons: the network and the topic.
static void drawNetInfo() {
  fillRect(0, 396, W, H - 396, 0);
  uint16_t hint = RGB565(120, 122, 145);
  drawTextCentered(F_SMALL, W / 2, 414, netLine().c_str(), hint);
  drawTextCentered(F_SMALL, W / 2, 436, topicLine().c_str(), hint);
}

static void openMenu() {
  appState = ST_MENU;
  dragging = 0;
  cardTgt = 0;
  cardP = 0;
  readBattery();
  drawMenu();
}

static void closeMenu() {
  prefs.putInt("bri", brightPct);
  prefs.putInt("vol", volumePct);
  appState = ST_FACE;
  forceRedraw = true;
}

static void menuLoop() {
  static uint32_t lastBatt = 0;
  targetScreen();
  if (millis() - lastBatt > 2000) {
    lastBatt = millis();
    readBattery();
    drawBatteryCard();
    pushRows(92, 64);
    drawNetInfo();
    pushRows(396, H - 396);
  }
  if (touchTap) {
    if (ty >= BRI_Y - 14 && ty <= BRI_Y + SL_H + 14) dragging = 1;
    else if (ty >= VOL_Y - 14 && ty <= VOL_Y + SL_H + 14) dragging = 2;
    else if (ty >= BTN_Y && ty < BTN_Y + 44 && tx >= SL_X1 - BTN_W) {
      closeMenu();
      return;
    } else if (ty >= BTN_Y && ty < BTN_Y + 44 && tx < SL_X0 + BTN_W) {
      closeMenu();
      startPortal();
      return;
    }
  }
  if (touchDown && dragging) {
    int pct = constrain((tx - SL_X0) * 100 / (SL_X1 - SL_X0), 0, 100);
    if (dragging == 1) {
      pct = max(5, pct);  // never fully black, or the menu becomes unreachable
      if (pct != brightPct) {
        brightPct = pct;
        panel->setBrightness(brightPct * 255 / 100);
        drawSliderLabel(BRI_Y - 30, "Brightness", brightPct);
        drawSlider(BRI_Y, brightPct, RGB565(255, 210, 90));
        pushSlider(BRI_Y - 30, BRI_Y);
      }
    } else if (pct != volumePct) {
      volumePct = pct;
      volChanged = true;
      applyVolume();
      drawSliderLabel(VOL_Y - 30, "Volume", volumePct);
      drawSlider(VOL_Y, volumePct, RGB565(255, 120, 220));
      pushSlider(VOL_Y - 30, VOL_Y);
    }
  }
  if (touchUp) {
    if (dragging == 2 && volChanged) play(SND_GO);  // preview the new volume
    dragging = 0;
    volChanged = false;
  }
}

// ---------------------------------------------------------------- face loop
static float tiltX = 0, tiltY = 0;
static float lookX = 0, lookY = 0, lookTX = 0, lookTY = 0;
static uint32_t nextLook = 0, nextBlink = 0, blinkT = 0, winkT = 0;
static uint32_t touchT0 = 0;
static bool touchOnFace = false;
static uint32_t pfRender, renders, bandsDrawn;  // worst-case frame time (us), frames and bands per log interval

static void faceLoop(float dt, uint32_t ms, bool button) {
  // buttons pin the details card open or closed
  static bool cardHeld = false, cardPinned = false;
  if (button && haveReport) {
    cardPinned = !cardPinned;
    play(SND_CLICK, 0.4f);
  }

  // touch: top bar opens settings, hold shows the details card, a short tap makes it wink (or closes a pinned card)
  if (touchTap) {
    if (ty < HUD_H + 8) {
      cardPinned = false;
      openMenu();
      return;
    }
    touchT0 = ms;
    touchOnFace = true;
  }
  if (touchDown && touchOnFace && !cardHeld && !cardPinned && ms - touchT0 > 350) {
    cardHeld = true;
    play(SND_CLICK, 0.4f);
  }
  if (touchUp) {
    if (touchOnFace && !cardHeld && ms - touchT0 < 350) {
      if (cardPinned) cardPinned = false;
      else {
        winkT = ms;
        play(SND_CHIRP);
      }
    }
    cardHeld = false;
    touchOnFace = false;
  }
  cardTgt = (cardHeld || cardPinned) && haveReport;

  // blend every knob toward its target
  Look tgt = targetLook();
  float k = 1 - expf(-dt * 5), *c = (float *)&cur, *g = (float *)&tgt, settle = 0;
  for (size_t i = 0; i < sizeof(Look) / sizeof(float); i++) {
    c[i] += (g[i] - c[i]) * k;
    settle = max(settle, fabsf(g[i] - c[i]));
  }
  bool recolor = false;  // the grading knobs recolor the whole scene, pot and soil included
  for (float Look::*f : { &Look::gray, &Look::dim, &Look::heat, &Look::chill, &Look::wet, &Look::dry })
    recolor |= fabsf(tgt.*f - cur.*f) > 0.004f;
  surprise = max(0.0f, surprise - dt * 2);
  float cardPrev = cardP;
  cardP += (cardTgt - cardP) * min(1.0f, dt * 14);
  if (fabsf(cardTgt - cardP) < 0.003f) cardP = cardTgt;

  // gaze: idle glances, scanning while connecting, looking up when lost, following the tilt
  float t = ms / 1000.0f;
  if (ms > nextLook) {
    nextLook = ms + 1200 + random(2800);
    bool center = random(3) == 0;
    lookTX = center ? 0 : random(-100, 101) / 100.0f;
    lookTY = center ? 0 : random(-60, 61) / 100.0f;
  }
  float gx = lookTX, gy = lookTY + (haveReport && rep.mood == SAD ? 0.4f : 0);
  if (conn == C_WIFI_CONNECTING || conn == C_MQTT_CONNECTING) { gx = sinf(t * 1.8f) * 0.9f; gy = 0.1f; }
  if (conn == C_NO_WIFI || conn == C_NO_BROKER) { gx = 0.5f; gy = -0.8f; }
  if (showCond(CND_WATERING)) { gx = 0.7f; gy = -0.7f; }  // watching the watering can
  gx = constrain(gx + tiltX * 1.2f, -1.0f, 1.0f);
  gy = constrain(gy + tiltY * 1.2f, -1.0f, 1.0f);
  lookX += (gx - lookX) * min(1.0f, dt * 8);
  lookY += (gy - lookY) * min(1.0f, dt * 8);

  // blinks and winks
  if (ms > nextBlink) {
    blinkT = ms;
    nextBlink = ms + 2200 + random(3500);
  }
  float blink = ms - blinkT < 160 ? fabsf((float)(ms - blinkT) - 80) / 80.0f : 1;
  float openL = (1 - cur.sleep) * blink, openR = openL;
  if (ms - winkT < 450) openR *= fabsf((float)(ms - winkT) - 225) / 225.0f;

  // status bar four times a second (pulsing dot, battery)
  static uint32_t lastBar = 0;
  if (forceRedraw || ms - lastBar > 250) {
    lastBar = ms;
    drawStatusBar(ms);
  }

  // scene at up to ~40 fps, redrawing only the bands that changed
  static uint32_t lastFrame = 0, lastCard = 0;
  static float lastPlantBottom = H, lastPlantLeft = 0, lastPlantRight = W, drawnL = -1, drawnR = -1, drawnX = 9, drawnY = 9, drawnS = -1;
  if (!forceRedraw && ms - lastFrame < 25) return;
  prepareFrame(ms, openL, openR, lookX, lookY);
  bool faceMoved = fabsf(openL - drawnL) > 0.01f || fabsf(openR - drawnR) > 0.01f || fabsf(lookX - drawnX) > 0.004f ||
                   fabsf(lookY - drawnY) > 0.004f || fabsf(surprise - drawnS) > 0.004f;
  int xa = W, xb = 0, ya = H, yb = 0;
  auto dirty = [&](int x0, int y0, int x1, int y1) {
    xa = min(xa, x0); ya = min(ya, y0); xb = max(xb, x1); yb = max(yb, y1);
  };
  bool cardStill = cardP == 1 && cardPrev == 1;
  if (forceRedraw || recolor || cardP != cardPrev || (cardStill && ms - lastCard >= 1000)) {
    dirty(0, HUD_H, W, H);
    lastCard = ms;
  } else if (cardP == 0) {
    if (settle > 0.004f) dirty(60, FACE_TOP, 310, FACE_BOT);  // expression changing
    dirty((int)min(fr.plantLeft, lastPlantLeft), HUD_H, (int)max(fr.plantRight, lastPlantRight) + 1,
          (int)max(fr.plantBottom, lastPlantBottom) + 1);  // the plant always sways
    if (faceMoved || tearActive() || sweatActive() || cur.wave > 0.01f || fr.faceDX != 0) dirty(66, FACE_TOP, 302, FACE_BOT);
    if (overlayActive()) dirty(200, 56, 340, RIM_Y + 6);
  }
  lastFrame = ms;
  forceRedraw = false;
  if (ya >= yb) return;
  uint32_t t0 = micros();
  renderRect(xa, ya, xb, yb);
  pfRender = max(pfRender, (uint32_t)micros() - t0);
  bandsDrawn += (min(yb, H) - max(ya, HUD_H)) * (min(xb, W) - max(xa, 0)) / (W * BAND_H);
  renders++;
  lastPlantBottom = fr.plantBottom;
  lastPlantLeft = fr.plantLeft;
  lastPlantRight = fr.plantRight;
  if (ya <= FACE_TOP && yb >= FACE_BOT) {
    drawnL = openL; drawnR = openR; drawnX = lookX; drawnY = lookY; drawnS = surprise;
  }
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);  // never stall when nobody reads the USB log
  pinMode(BOOT_BTN, INPUT_PULLUP);

  Wire.begin(IIC_SDA, IIC_SCL);
  if (expander.begin(0x20)) {
    // Pulse the display/touch reset lines on the IO expander
    for (int i = 0; i < 3; i++) expander.pinMode(i, OUTPUT);
    for (int i = 0; i < 3; i++) expander.digitalWrite(i, LOW);
    delay(20);
    for (int i = 0; i < 3; i++) expander.digitalWrite(i, HIGH);
  } else {
    Serial.println("IO expander not found");
  }

  delay(100);  // let the touch chip come out of reset
  bool v2 = !i2cPresent(FT3168_DEVICE_ADDRESS) && i2cPresent(CST816T_DEVICE_ADDRESS);
  Serial.printf("Board: %s\n", v2 ? "V2 (CO5300/CST820)" : "original (SH8601/FT3168)");
  if (v2) {
    panel = new Arduino_CO5300(bus, GFX_NOT_DEFINED, 0, W, H, 16, 0, 0, 0);
    touch.reset(new Arduino_CST816x(IIC_Bus, CST816T_DEVICE_ADDRESS, DRIVEBUS_DEFAULT_VALUE, TP_INT, touchISR));
  } else {
    panel = new Arduino_SH8601(bus, GFX_NOT_DEFINED, 0, W, H);
    touch.reset(new Arduino_FT3x68(IIC_Bus, FT3168_DEVICE_ADDRESS, DRIVEBUS_DEFAULT_VALUE, TP_INT, touchISR));
  }
  while (!touch->begin()) {
    Serial.println("touch init failed, retrying");
    delay(1000);
  }
  if (v2)
    touch->IIC_Write_Device_State(touch->Arduino_IIC_Touch::Device::TOUCH_DEVICE_INTERRUPT_MODE,
                                  touch->Arduino_IIC_Touch::Device_Mode::TOUCH_DEVICE_INTERRUPT_PERIODIC);
  else
    touch->IIC_Write_Device_State(touch->Arduino_IIC_Touch::Device::TOUCH_POWER_MODE,
                                  touch->Arduino_IIC_Touch::Device_Mode::TOUCH_POWER_MONITOR);

  canvas = new Arduino_Canvas(W, H, panel);
  if (!canvas->begin(80000000)) Serial.println("canvas alloc failed");
  fb = canvas->getFramebuffer();
  patch = (uint16_t *)heap_caps_malloc(W * BAND_H * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  if (!patch) patch = (uint16_t *)malloc(W * BAND_H * 2);
  prefs.begin("plantface", false);
  brightPct = constrain((int)prefs.getInt("bri", 90), 5, 100);
  volumePct = constrain((int)prefs.getInt("vol", 70), 0, 100);
  panel->setBrightness(brightPct * 255 / 100);
  canvas->fillScreen(0);
  canvas->flush();

  if (!qmi.begin(Wire, QMI8658_L_SLAVE_ADDRESS, IIC_SDA, IIC_SCL)) Serial.println("QMI8658 not found");
  qmi.configAccelerometer(SensorQMI8658::ACC_RANGE_4G, SensorQMI8658::ACC_ODR_250Hz, SensorQMI8658::LPF_MODE_0);
  qmi.enableAccelerometer();

  audioInit();
  powerInit();
  readBattery();

  netBegin();  // Wi-Fi and AWS IoT, or the Wi-Fi setup screen when no network is saved
  Serial.println("PlantFace ready");
}

void loop() {
  static uint32_t last = micros(), bootDown = 0, logT = 0, frames = 0, lastPwr = 0, lastBatt = 0;
  static bool bootLongFired = false;
  uint32_t nowUs = micros(), ms = millis();
  float dt = min(0.05f, (nowUs - last) / 1e6f);
  last = nowUs;

  float ax, ay, az;
  if (qmi.getDataReady() && qmi.getAccelerometer(ax, ay, az)) {
    tiltX = tiltX * 0.8f + GRAV_X(ax, ay) * 0.2f;
    tiltY = tiltY * 0.8f + GRAV_Y(ax, ay) * 0.2f;
  }
  readTouch();
  if (ms - lastPwr > 60) {
    lastPwr = ms;
    pollPowerKey();
  }
  if (ms - lastBatt > 5000) {
    lastBatt = ms;
    readBattery();
  }
  bool pwr = pwrShortPress;
  pwrShortPress = false;

  // BOOT: short press (released within 800 ms) or hold 1 s
  bool boot = digitalRead(BOOT_BTN) == LOW, bootShort = false, bootLong = false;
  if (boot && !bootDown) bootDown = ms;
  if (boot && bootDown && !bootLongFired && ms - bootDown > 1000) bootLong = bootLongFired = true;
  if (!boot && bootDown) {
    bootShort = !bootLongFired && ms - bootDown < 800;
    bootDown = 0;
    bootLongFired = false;
  }

  netLoop(ms);
  if (appState == ST_SETUP) {
    setupScreenLoop(pwr || bootShort || bootLong);
  } else if (appState == ST_MENU) {
    if (pwr || bootShort || bootLong) closeMenu();
    else menuLoop();
  } else if (bootLong) {
    openMenu();
  } else {
    faceLoop(dt, ms, pwr || bootShort);
  }

  frames++;
  if (ms - logT > 2000) {
    Serial.printf("fps=%u loops=%u screens/frame=%.2f worst frame=%uus mood=%s cond=%d conn=%s card=%.2f tilt=(%.2f,%.2f) | batt %s %d%% %dmV chg=%d usb=%d bri=%d vol=%d | %s\n",
                  renders / 2, frames / 2, renders ? (float)bandsDrawn / renders * BAND_H * W / ((H - HUD_H) * W) : 0.0f, pfRender,
                  haveReport ? MOOD_NAME[rep.mood] : "-", haveReport ? rep.cond : -1, connText(), cardP, tiltX, tiltY,
                  pmuOk ? (batt.present ? "yes" : "none") : "no-pmu", batt.pct, batt.mv, batt.charging, batt.usb, brightPct, volumePct,
                  netSummary().c_str());
    pfRender = renders = bandsDrawn = 0;
    frames = 0;
    logT = ms;
  }
}
