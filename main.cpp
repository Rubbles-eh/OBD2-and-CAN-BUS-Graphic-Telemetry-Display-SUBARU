// WRX telemetry display - portrait 320x480
// ESP32-S3 N16R8 + 3.5" resistive TFT (TFT_eSPI)
// Board / pin / TFT_eSPI config lives in include/board_*.h (force-included by platformio.ini).
//
// Data source (see DATA_SOURCE below; default AUTO = detect at boot while the splash shows progress):
//   CAN    : external CAN transceiver, TWAI in LISTEN_ONLY mode (never ACKs or transmits).
//   K-LINE : external K-line transceiver (L9637D / MC33290 style) on OBD pin 7. ACTIVE bus:
//            we init the ECU and poll standard OBD2 Mode 01 PIDs (ISO 9141-2 / ISO 14230-4).
//
// Pages:  splash -> [1] DATA (text rows) <-> [2] GAUGES (graphic)
//   tap       = next page
//   long press (~1s) = hidden MONITOR page (tap to leave)
//
// CAN:    IDs / byte layouts in SIGNALS[] are PLACEHOLDERS (id = 0). Use the monitor page
//         to find what the car broadcasts, then fill them in.
// K-LINE: PIDs are in KL_PIDS[] (standard OBD2). Monitor page shows id = 0x100|PID and the
//         raw data bytes of each response.

// ---------------- Data source ----------------
//   -DDATA_SOURCE=2  AUTO   (default) detect at boot: CAN first, then K-line. The splash shows progress.
//                           CAN is only probed if at least one CAN signal is mapped in SIGNALS[].
//   -DDATA_SOURCE=0  CAN    only (TWAI listen-only; use this to sniff IDs with the monitor page)
//   -DDATA_SOURCE=1  K-LINE only
#define SRC_CAN    0
#define SRC_KLINE  1
#define SRC_AUTO   2
#ifndef DATA_SOURCE
#define DATA_SOURCE SRC_AUTO
#endif
#define USE_CAN    (DATA_SOURCE == SRC_CAN   || DATA_SOURCE == SRC_AUTO)
#define USE_KLINE  (DATA_SOURCE == SRC_KLINE || DATA_SOURCE == SRC_AUTO)

#define CAN_PROBE_MS  1500      // AUTO: how long to listen for CAN traffic before trying K-line
#define BOOT_MAX_MS   12000     // splash gives up waiting for a link after this (detection keeps retrying)

#if DATA_SOURCE == SRC_AUTO
  #define SRC_BUILD_LABEL "AUTO-DETECT  CAN / K-LINE"
#elif DATA_SOURCE == SRC_KLINE
  #define SRC_BUILD_LABEL "K-LINE  OBD2"
#else
  #define SRC_BUILD_LABEL "CAN  LISTEN-ONLY"
#endif

#if USE_KLINE
  #ifndef KL_TX_PIN
  #define KL_TX_PIN        17     // ESP32 UART TX -> transceiver TXD (override in board_*.h)
  #endif
  #ifndef KL_RX_PIN
  #define KL_RX_PIN        18     // ESP32 UART RX <- transceiver RXD
  #endif
  #define KL_INIT_AUTO     0      // try fast init (14230), then 5-baud (9141 / 14230 slow)
  #define KL_INIT_SLOW     1      // 5-baud init only
  #define KL_INIT_FAST     2      // ISO 14230-4 fast init only
  #ifndef KL_INIT_MODE
  #define KL_INIT_MODE     KL_INIT_AUTO
  #endif
  #define KL_BAUD          10400
  #define KL_IDLE_MS       300    // bus idle before an init
  #define KL_P2_MAX_MS     100    // max wait for ECU to start answering a request
  #define KL_BYTE_TIMEOUT_MS 30   // max gap between bytes of one response
  #define KL_P3_MS         55     // min gap between a response and the next request
  #define KL_P4_MS         5      // gap between bytes of a request
  #define KL_MAX_FAILS     8      // consecutive failed requests before re-initialising
#endif

#include <Arduino.h>
#include <TFT_eSPI.h>
#if USE_CAN
#include "driver/twai.h"
#endif
#include "gforce.h"
GForce gforce;
#include "shiftleds.h"
ShiftLeds shiftleds;
#include "bg_gauges.h"

// Runtime state (set by the source tasks, read by the UI / splash)
enum ActiveSrc : uint8_t { ASRC_NONE, ASRC_CAN, ASRC_KLINE };
static volatile ActiveSrc activeSrc = ASRC_NONE;
static const char* volatile bootMsg = "Starting...";    // live status text for the splash
static volatile int bootPct = 0;                         // 0-100 progress hint for the splash
static void bootSet(const char* msg, int pct) { bootMsg = msg; bootPct = pct; }

// ---------------- Config ----------------
#ifndef CAN_TX_PIN
#define CAN_TX_PIN   38
#endif
#ifndef CAN_RX_PIN
#define CAN_RX_PIN   39

// Fonts used by the UI
#define LOAD_GLCD
#define LOAD_FONT2
#define LOAD_FONT4
#define LOAD_FONT6
#define LOAD_FONT7
#define LOAD_GFXFF     // FreeFonts: splash + big speed numeral

// SPI speeds
#define SPI_FREQUENCY       80000000
#define SPI_READ_FREQUENCY  20000000
#define SPI_TOUCH_FREQUENCY  2500000
#endif
#ifndef DEMO_MODE
#define DEMO_MODE    1      // 1 = simulated data, CAN disabled (layout testing)
#endif
#ifndef SPRITE_DEPTH
#define SPRITE_DEPTH 16     // use 8 on boards without PSRAM (plain ESP32 / CYD)
#endif

// Gauges-page background (320x480 RGB565). Expects include/bg_gauges.h to define:
//   const uint16_t bg_gauges[320 * 480] PROGMEM = { ... };
// If your array has a different name/header, change the include + BG_GAUGES below.
#if __has_include("bg_gauges.h")
  #define BG_GAUGES       bg_gauges
  #define HAVE_GAUGE_BG   1
#else
  #warning "bg_gauges.h NOT FOUND - gauges page will be black. Put it in include/ or src/"
  #define HAVE_GAUGE_BG   0     // no image found: gauges page falls back to a black background
#endif
#if HAVE_GAUGE_BG
  // Fails the build (instead of crashing at runtime) if the array is the wrong size/type.
  static_assert(sizeof(BG_GAUGES) / sizeof(BG_GAUGES[0]) == 320 * 480,
                "bg_gauges must be uint16_t[320*480] (153600 entries)");
  static_assert(sizeof(BG_GAUGES[0]) == 2, "bg_gauges must be 16-bit RGB565 (uint16_t)");
#endif
#ifndef GAUGE_BG_SWAP
#define GAUGE_BG_SWAP    true   // true for the usual image2cpp-style little-endian RGB565 arrays
#endif

// K-line polls are slower (slow PIDs refresh ~1x/sec), so allow a longer stale window there.
static uint32_t staleMs() { return activeSrc == ASRC_KLINE ? 3000 : 1000; }
#define SERIAL_SNIFF false
#define CAN_TIMING   TWAI_TIMING_CONFIG_500KBITS()   // try 250/125 if silent

#define SPLASH_MS     2200
#define LONG_PRESS_MS 1000

// Gauge ranges / thresholds (display units)
#define RPM_MAX      8000.0f
#define RPM_WARN     6000.0f
#define RPM_REDLINE  6500.0f
#define COOL_MIN     120.0f   // deg F
#define COOL_MAX     260.0f
#define BOOST_MIN    -15.0f   // psi
#define BOOST_MAX     25.0f
#define OIL_MAX      100.0f   // psi

// Touch calibration (only press detection is used right now, so this is optional)
static uint16_t calData[5] = {300, 3600, 300, 3600, 1};

// Colors (RGB565)
#define C_BG     TFT_BLACK
#define C_HDR    0x0191
#define C_ACCENT 0x1C9F
#define C_TRACK  0x2946
#define C_REDDIM 0x5800
#define C_DIM    0x7BEF

// ---------------- Signal table ----------------
enum SigIdx { S_SPEED, S_RPM, S_COOLANT, S_BOOST, S_OIL, S_BRAKE, S_THROTTLE, S_AFR, S_COUNT };

struct Signal {
  const char* name;
  uint32_t id;        // 0 = unmapped
  uint8_t  startByte;
  uint8_t  len;       // 1-4 bytes
  bool     bigEndian;
  bool     isSigned;
  float    scale;     // value = raw * scale + offset
  float    offset;
  float    value;
  uint32_t lastMs;
};

// Units after scale/offset:
//   SPEED km/h | RPM rpm | COOLANT deg C | BOOST kPa ABSOLUTE (MAP) | OIL psi
//   BRAKE % | THROTTLE % | AFR air:fuel ratio (placeholder, unmapped)
Signal SIGNALS[S_COUNT] = {
  // name        id  sb len big   sgn   scale   off  val lastMs
  {"SPEED",      0,  0, 2, false, false, 1.0f,   0,  0, 0},
  {"RPM",        0,  0, 2, false, false, 1.0f,   0,  0, 0},
  {"COOLANT",    0,  0, 1, false, false, 1.0f, -40,  0, 0},
  {"BOOST",      0,  0, 1, false, false, 1.0f,   0,  0, 0},
  {"OIL",        0,  0, 1, false, false, 1.0f,   0,  0, 0},
  {"BRAKE",      0,  0, 1, false, false, 1.0f,   0,  0, 0},
  {"THROTTLE",   0,  0, 1, false, false, 1.0f,   0,  0, 0},
  {"AFR",        0,  0, 1, false, false, 1.0f,   0,  0, 0},
};

// ---------------- CAN monitor table ----------------
struct MonEntry {
  uint32_t id;
  uint8_t  dlc;
  uint8_t  data[8];
  uint32_t count;
  uint32_t lastMs;
};
#define MON_MAX 64
static MonEntry mon[MON_MAX];
static volatile int monCount = 0;
static volatile uint32_t totalFrames = 0;
static volatile uint32_t lastFrameMs = 0;   // last good CAN frame / K-line response

// Record one message in the monitor table (CAN frame, or K-line PID response).
static void monRecord(uint32_t id, uint8_t dlc, const uint8_t* data, uint32_t now) {
  int idx = -1;
  for (int i = 0; i < monCount; i++) if (mon[i].id == id) { idx = i; break; }
  if (idx < 0 && monCount < MON_MAX) { idx = monCount; mon[idx].id = id; mon[idx].count = 0; monCount = monCount + 1; }
  if (idx >= 0) {
    mon[idx].dlc = dlc;
    memset(mon[idx].data, 0, 8);
    memcpy(mon[idx].data, data, dlc > 8 ? 8 : dlc);
    mon[idx].count++;
    mon[idx].lastMs = now;
  }
}

// ---------------- Globals ----------------
TFT_eSPI tft = TFT_eSPI();
TFT_eSprite sprG = TFT_eSprite(&tft);   // boost arc + header text
TFT_eSprite sprV = TFT_eSprite(&tft);   // boost value inside the red/black box
TFT_eSprite sprR = TFT_eSprite(&tft);   // rpm readout
TFT_eSprite sprA = TFT_eSprite(&tft);   // afr readout
TFT_eSprite sprB = TFT_eSprite(&tft);   // throttle + brake bars
static bool spritesOk = false;

enum Page { PAGE_TEXT, PAGE_GRAPHIC, PAGE_MONITOR };
static Page page = PAGE_TEXT;

#define HDR_H 30

// ---------------- CAN ----------------
#if USE_CAN
static bool canInit() {
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(
      (gpio_num_t)CAN_TX_PIN, (gpio_num_t)CAN_RX_PIN, TWAI_MODE_LISTEN_ONLY);
  g.rx_queue_len = 128;
  twai_timing_config_t t = CAN_TIMING;
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  if (twai_driver_install(&g, &t, &f) != ESP_OK) { Serial.println("TWAI install failed"); return false; }
  if (twai_start() != ESP_OK) { Serial.println("TWAI start failed"); twai_driver_uninstall(); return false; }
  Serial.println("TWAI started (listen-only)");
  return true;
}

static float extractRaw(const Signal& s, const uint8_t* d) {
  uint32_t raw = 0;
  for (uint8_t i = 0; i < s.len; i++) {
    uint8_t b = d[s.startByte + (s.bigEndian ? i : (s.len - 1 - i))];
    raw = (raw << 8) | b;
  }
  if (s.isSigned) {
    uint8_t bits = s.len * 8;
    if (bits < 32 && (raw & (1UL << (bits - 1)))) raw |= (0xFFFFFFFFUL << bits);
    return (float)(int32_t)raw;
  }
  return (float)raw;
}

static void handleFrame(const twai_message_t& m) {
  totalFrames++;
  uint32_t now = millis();
  lastFrameMs = now;

  monRecord(m.identifier, m.data_length_code, m.data, now);

  for (int i = 0; i < S_COUNT; i++) {
    Signal& s = SIGNALS[i];
    if (s.id == 0 || s.id != m.identifier) continue;
    if (s.startByte + s.len > m.data_length_code) continue;
    s.value = extractRaw(s, m.data) * s.scale + s.offset;
    s.lastMs = now;
  }

#if SERIAL_SNIFF
  Serial.printf("%03X [%d]", (unsigned)m.identifier, m.data_length_code);
  for (int i = 0; i < m.data_length_code; i++) Serial.printf(" %02X", m.data[i]);
  Serial.println();
#endif
}

static void canTask(void*) {
  twai_message_t msg;
  for (;;) {
    if (twai_receive(&msg, pdMS_TO_TICKS(20)) == ESP_OK) {
      if (!msg.rtr) handleFrame(msg);
    }
  }
}
#endif  // USE_CAN

// ---------------- K-line OBD2 (ISO 9141-2 / ISO 14230-4 KWP2000) ----------------
#if USE_KLINE
// Hardware: K-line transceiver between the ESP32 UART (3.3 V) and OBD-II pin 7, with the
// K-line pulled up to +12 V (~510 ohm). The transceiver echoes every byte we send back on
// RX (half-duplex); that echo is read and discarded in klSend().
//
// Only standard Mode 01 PIDs are used. OIL and BRAKE have no standard PID (len = 0 = unmapped).
struct KlPid {
  uint8_t pid;
  uint8_t len;      // response data bytes, 0 = unmapped
  uint8_t everyN;   // poll every Nth round (1 = every round)
  float   scale;    // value = raw * scale + offset  (raw = big-endian data bytes)
  float   offset;
};
// Indexed by SigIdx. Units match SIGNALS[] (km/h, rpm, deg C, kPa absolute, %, AFR).
static const KlPid KL_PIDS[S_COUNT] = {
  // pid   len everyN scale          offset
  {0x0D,  1,  2,    1.0f,           0},      // SPEED     km/h
  {0x0C,  2,  1,    0.25f,          0},      // RPM       (256A+B)/4
  {0x05,  1,  4,    1.0f,         -40},      // COOLANT   A-40 deg C
  {0x0B,  1,  1,    1.0f,           0},      // BOOST     MAP kPa absolute
  {0x00,  0,  0,    1.0f,           0},      // OIL       (no standard PID)
  {0x00,  0,  0,    1.0f,           0},      // BRAKE     (no standard PID)
  {0x11,  1,  1,    100.0f / 255.0f, 0},     // THROTTLE  %
  {0x44,  2,  2,    14.7f / 32768.0f, 0},    // AFR       COMMANDED equiv. ratio (lambda) * 14.7
};

static HardwareSerial& kl = Serial1;
static bool    klKwp = false;            // false = ISO 9141-2 headers (68 6A F1), true = ISO 14230 (C2 33 F1)
static uint8_t klMiss[S_COUNT];          // consecutive misses per PID (unsupported PIDs back off)

static uint8_t klSum(const uint8_t* b, size_t n) { uint8_t s = 0; while (n--) s += *b++; return s; }
static void klFlush() { while (kl.available()) kl.read(); }

// Returns the byte, or -1 on timeout.
static int klReadByte(uint32_t timeoutMs) {
  uint32_t t0 = millis();
  do {
    if (kl.available()) return kl.read();
    vTaskDelay(1);
  } while (millis() - t0 < timeoutMs);
  return -1;
}

// Send a request byte by byte (P4 spacing) and swallow the transceiver's echo.
static void klSend(const uint8_t* msg, size_t n) {
  klFlush();
  for (size_t i = 0; i < n; i++) {
    kl.write(msg[i]);
    kl.flush();
    klReadByte(15);                      // echo (ignored)
    vTaskDelay(pdMS_TO_TICKS(KL_P4_MS));
  }
}

// Read one response frame. Length is derived from the header, so we return as soon as
// it is complete; a byte-gap timeout ends a short/garbled frame. Returns bytes read.
static size_t klReadFrame(uint8_t* buf, size_t cap, uint32_t firstMs, size_t dataLen) {
  int b = klReadByte(firstMs);
  if (b < 0) return 0;
  size_t n = 0;
  buf[n++] = (uint8_t)b;
  size_t total = klKwp ? (size_t)(3 + (buf[0] & 0x3F) + 1)   // fmt/tgt/src + data + cksum
                       : (size_t)(3 + 2 + dataLen + 1);      // hdr + 41 PID + data + cksum
  if (total > cap) total = cap;
  while (n < total) {
    b = klReadByte(KL_BYTE_TIMEOUT_MS);
    if (b < 0) break;
    buf[n++] = (uint8_t)b;
  }
  return n;
}

static bool klRequestPid(uint8_t pid, uint8_t dataLen, uint8_t* out) {
  uint8_t req[8];
  size_t n = 0;
  if (klKwp) { req[n++] = 0xC2; req[n++] = 0x33; req[n++] = 0xF1; }
  else       { req[n++] = 0x68; req[n++] = 0x6A; req[n++] = 0xF1; }
  req[n++] = 0x01;
  req[n++] = pid;
  req[n] = klSum(req, n); n++;
  klSend(req, n);

  uint8_t rx[16];
  size_t got = klReadFrame(rx, sizeof rx, KL_P2_MAX_MS, dataLen);
  if (got < (size_t)(3 + 2 + dataLen + 1)) return false;
  if (klSum(rx, got - 1) != rx[got - 1]) return false;
  if (rx[3] != 0x41 || rx[4] != pid) return false;
  memcpy(out, &rx[5], dataLen);
  return true;
}

// ISO 14230-4 fast init: 25 ms low + 25 ms high wake-up, then StartCommunication.
static bool klFastInit() {
  bootSet("K-line: fast init (ISO 14230-4)...", 40);
  kl.end();
  pinMode(KL_TX_PIN, OUTPUT);
  digitalWrite(KL_TX_PIN, HIGH);
  delay(KL_IDLE_MS);
  digitalWrite(KL_TX_PIN, LOW);  delay(25);
  digitalWrite(KL_TX_PIN, HIGH); delay(25);
  kl.begin(KL_BAUD, SERIAL_8N1, KL_RX_PIN, KL_TX_PIN);
  klFlush();

  klKwp = true;
  const uint8_t sc[] = {0xC1, 0x33, 0xF1, 0x81, 0x66};
  klSend(sc, sizeof sc);
  uint8_t rx[16];
  size_t got = klReadFrame(rx, sizeof rx, 100, 0);
  if (got < 5) return false;
  if (klSum(rx, got - 1) != rx[got - 1]) return false;
  return rx[3] == 0xC1;                  // positive StartCommunication response
}

// 5-baud init: address 0x33 sent at 5 baud (bit-banged), ECU answers 0x55 + key bytes.
static bool klSlowInit() {
  bootSet("K-line: 5-baud init, sending 0x33 (~2 s)...", 55);
  kl.end();
  pinMode(KL_TX_PIN, OUTPUT);
  digitalWrite(KL_TX_PIN, HIGH);
  delay(KL_IDLE_MS);
  const uint8_t addr = 0x33;
  digitalWrite(KL_TX_PIN, LOW); delay(200);                          // start bit
  for (int i = 0; i < 8; i++) { digitalWrite(KL_TX_PIN, (addr >> i) & 1); delay(200); }  // LSB first
  digitalWrite(KL_TX_PIN, HIGH); delay(200);                         // stop bit
  kl.begin(KL_BAUD, SERIAL_8N1, KL_RX_PIN, KL_TX_PIN);
  klFlush();

  if (klReadByte(600) != 0x55) return false;                         // sync
  bootSet("K-line: ECU answered, finishing handshake...", 85);
  int kb1 = klReadByte(50);
  int kb2 = klReadByte(50);
  if (kb1 < 0 || kb2 < 0) return false;
  delay(30);                                                         // W4
  kl.write((uint8_t)(~kb2 & 0xFF));                                  // echo back inverted KB2
  kl.flush();
  klReadByte(15);                                                    // transceiver echo
  if (klReadByte(100) != 0xCC) return false;                         // ECU answers ~0x33

  klKwp = !(kb1 == 0x08 && kb2 == 0x08);                             // 08 08 = ISO 9141-2, else 14230
  Serial.printf("K-line key bytes %02X %02X\n", kb1, kb2);
  return true;
}

static bool klConnect() {
#if KL_INIT_MODE != KL_INIT_SLOW
  if (klFastInit()) { Serial.println("K-line: fast init OK (ISO 14230-4)"); return true; }
#endif
#if KL_INIT_MODE != KL_INIT_FAST
  if (klSlowInit()) { Serial.printf("K-line: 5-baud init OK (%s)\n", klKwp ? "ISO 14230" : "ISO 9141-2"); return true; }
#endif
  return false;
}

// Poll PIDs until the link is lost. Returns when the caller should re-initialise.
static void klSession() {
  uint32_t round = 0;
  uint8_t consecFail = 0;
  memset(klMiss, 0, sizeof klMiss);
  bootSet("K-line: link up, reading PIDs", 95);
  for (;;) {
    for (int i = 0; i < S_COUNT; i++) {
      const KlPid& p = KL_PIDS[i];
      if (p.len == 0 || (round % p.everyN)) continue;
      if (klMiss[i] >= 3 && (round % 32)) continue;      // unsupported PID: retry only occasionally

      uint8_t d[4] = {0};
      if (klRequestPid(p.pid, p.len, d)) {
        uint32_t raw = 0;
        for (uint8_t k = 0; k < p.len; k++) raw = (raw << 8) | d[k];
        uint32_t now = millis();
        SIGNALS[i].value = raw * p.scale + p.offset;
        SIGNALS[i].lastMs = now;
        monRecord(0x100u | p.pid, p.len, d, now);
        totalFrames++;
        lastFrameMs = now;
        klMiss[i] = 0;
        consecFail = 0;
      } else {
        if (klMiss[i] < 255) klMiss[i]++;
        if (++consecFail >= KL_MAX_FAILS) {
          Serial.println("K-line link lost");
          return;
        }
      }
      vTaskDelay(pdMS_TO_TICKS(KL_P3_MS));
    }
    round++;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

#if DATA_SOURCE == SRC_KLINE
// K-line only build: init, poll, re-init forever.
static void klineTask(void*) {
  for (;;) {
    bootSet("K-line: initialising...", 30);
    if (!klConnect()) {
      Serial.println("K-line init failed, retrying");
      bootSet("K-line: no ECU response, retrying", 30);
      vTaskDelay(pdMS_TO_TICKS(3000));
      continue;
    }
    klSession();
  }
}
#endif

#if DATA_SOURCE == SRC_AUTO
// AUTO build: runs at boot (the splash shows bootMsg / bootPct) and keeps scanning if nothing
// answers (e.g. ignition off). CAN wins if it hears traffic, otherwise K-line is tried.
static bool canMapped() {
  for (int i = 0; i < S_COUNT; i++) if (SIGNALS[i].id != 0) return true;
  return false;
}

static void sourceTask(void*) {
  for (;;) {
    monCount = 0;

    // 1) CAN (listen-only). Only worth probing if some CAN signal is mapped.
    if (canMapped()) {
      bootSet("Listening for CAN bus (listen-only)...", 10);
      if (canInit()) {
        uint32_t before = totalFrames, t0 = millis();
        twai_message_t msg;
        while (millis() - t0 < CAN_PROBE_MS && totalFrames == before) {
          if (twai_receive(&msg, pdMS_TO_TICKS(20)) == ESP_OK && !msg.rtr) handleFrame(msg);
        }
        if (totalFrames != before) {
          activeSrc = ASRC_CAN;
          Serial.println("Source: CAN");
          canTask(nullptr);                 // never returns
        }
        twai_stop();
        twai_driver_uninstall();
        bootSet("No CAN traffic heard", 25);
        vTaskDelay(pdMS_TO_TICKS(300));
      }
    } else {
      bootSet("CAN signals not mapped - skipping CAN", 10);
      vTaskDelay(pdMS_TO_TICKS(500));
    }

    // 2) K-line (active OBD2 polling)
    bootSet("Trying K-line OBD2...", 30);
    if (klConnect()) {
      activeSrc = ASRC_KLINE;
      Serial.println("Source: K-line");
      klSession();                          // returns when the link is lost
      activeSrc = ASRC_NONE;
      bootSet("K-line link lost - rescanning", 10);
    } else {
      bootSet("No ECU answered - retrying", 30);
      vTaskDelay(pdMS_TO_TICKS(2000));
    }
  }
}
#endif  // SRC_AUTO
#endif  // USE_KLINE

#if DEMO_MODE
// Simulated drive cycle so the layout can be tested with no CAN bus attached.
static void setSig(SigIdx i, float v, uint32_t now) { SIGNALS[i].value = v; SIGNALS[i].lastMs = now; }

static void demoUpdate() {
  static uint32_t last = 0;
  uint32_t now = millis();
  if (now - last < 30) return;
  last = now;
  float t    = now / 1000.0f;
  float load = 0.5f + 0.5f * sinf(t * 0.5f);                       // 0..1
  float thr  = 100.0f * (0.5f + 0.5f * sinf(t * 0.5f + 0.4f));     // %
  float rpm  = 900.0f + 5800.0f * load + 80.0f * sinf(t * 9.0f);
  float kph  = 5.0f + 175.0f * (0.5f + 0.5f * sinf(t * 0.3f));
  float psi  = -10.0f + 26.0f * (thr / 100.0f);                    // gauge psi
  float cool = 88.0f + 28.0f * (0.5f + 0.5f * sinf(t * 0.07f));    // deg C
  setSig(S_SPEED,    kph, now);
  setSig(S_RPM,      rpm, now);
  setSig(S_COOLANT,  cool, now);
  setSig(S_BOOST,    101.3f + psi * 6.89476f, now);                // kPa absolute
  setSig(S_OIL,      25.0f + 45.0f * load, now);
  setSig(S_BRAKE,    (sinf(t * 0.5f + 3.6f) > 0.85f) ? 80.0f : 0.0f, now);
  setSig(S_THROTTLE, thr, now);
  setSig(S_AFR,      14.7f - 2.5f * (thr / 100.0f) + 0.3f * sinf(t * 2.0f), now);
  shiftleds.setRPM(rpm);
}
#endif

// ---------------- Display values ----------------
struct Disp { bool ok; float v; char txt[12]; uint16_t color; };

// A signal is "mapped" if the active source can provide it (CAN: id set; K-line: has a PID).
static bool sigMapped(int i) {
#if USE_KLINE
  if (activeSrc == ASRC_KLINE) return KL_PIDS[i].len != 0;
#endif
  return SIGNALS[i].id != 0;
}
static bool fresh(SigIdx i) {
  const Signal& s = SIGNALS[i];
  return (DEMO_MODE || sigMapped(i)) && s.lastMs != 0 && (millis() - s.lastMs) < staleMs();
}
static float clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }

static Disp getDisp(SigIdx i) {
  Disp d;
  d.ok = fresh(i);
  d.v = 0;
  d.color = C_DIM;
  strcpy(d.txt, "---");
  if (!d.ok) return d;

  float raw = SIGNALS[i].value;
  switch (i) {
    case S_SPEED:
      d.v = raw * 0.621371f;                          // km/h -> mph
      snprintf(d.txt, sizeof d.txt, "%d", (int)roundf(d.v));
      d.color = TFT_WHITE;
      break;
    case S_RPM:
      d.v = roundf(raw / 10.0f) * 10.0f;
      snprintf(d.txt, sizeof d.txt, "%d", (int)d.v);
      d.color = d.v >= RPM_REDLINE ? TFT_RED : (d.v >= RPM_WARN ? TFT_ORANGE : TFT_CYAN);
      break;
    case S_COOLANT:
      d.v = raw * 1.8f + 32.0f;                       // C -> F
      snprintf(d.txt, sizeof d.txt, "%d", (int)roundf(d.v));
      d.color = d.v < 160 ? TFT_SKYBLUE : (d.v < 225 ? TFT_GREEN : (d.v < 235 ? TFT_ORANGE : TFT_RED));
      break;
    case S_BOOST:
      d.v = (raw - 101.3f) * 0.145038f;               // kPa abs -> psi gauge
      snprintf(d.txt, sizeof d.txt, "%.1f", d.v);
      d.color = d.v <= 0 ? TFT_SKYBLUE : (d.v < 15 ? TFT_GREEN : (d.v < 20 ? TFT_ORANGE : TFT_RED));
      break;
    case S_OIL:
      d.v = raw;
      snprintf(d.txt, sizeof d.txt, "%d", (int)roundf(d.v));
      d.color = d.v < 10 ? TFT_RED : (d.v <= 80 ? TFT_GREEN : TFT_ORANGE);
      break;
    case S_BRAKE:
      d.v = raw;
      snprintf(d.txt, sizeof d.txt, "%d", (int)roundf(d.v));
      d.color = TFT_RED;
      break;
    case S_THROTTLE:
      d.v = raw;
      snprintf(d.txt, sizeof d.txt, "%d", (int)roundf(d.v));
      d.color = TFT_GREEN;
      break;
    case S_AFR:
    default:
      d.v = raw;
      snprintf(d.txt, sizeof d.txt, "%.1f", d.v);
      d.color = TFT_YELLOW;
      break;
  }
  return d;
}

// ---------------- Header ----------------
static uint8_t lastCanState = 255;

static void drawHeader(const char* title, const char* pg) {
  tft.fillRect(0, 0, 320, HDR_H, C_HDR);
  tft.setTextPadding(0);
  tft.setTextColor(TFT_WHITE, C_HDR);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(title, 10, HDR_H / 2, 2);
  tft.setTextDatum(MR_DATUM);
  tft.drawString(pg, 282, HDR_H / 2, 2);
  lastCanState = 255;
}

// Link state for the header dot: 0 none yet, 1 stale, 2 live, 3 demo (CAN frames or K-line responses)
static uint8_t canState() {
#if DEMO_MODE
  return 3;
#else
  return (totalFrames == 0) ? 0 : ((millis() - lastFrameMs) < 500 ? 2 : 1);
#endif
}
static uint16_t canColor(uint8_t st) {
  return (st == 3) ? TFT_MAGENTA : (st == 2) ? TFT_GREEN : (st == 1 ? TFT_ORANGE : TFT_RED);
}

static void updateHeader() {
  if (page == PAGE_GRAPHIC) return;     // gauges page draws its own header text inside sprG
  uint8_t st = canState();
  if (st == lastCanState) return;
  lastCanState = st;
  tft.fillCircle(302, HDR_H / 2, 6, canColor(st));
}

// ---------------- Splash ----------------
static void para(int x, int y, int w, int h, int skew, uint16_t c) {
  tft.fillTriangle(x + skew, y, x + skew + w, y, x, y + h, c);
  tft.fillTriangle(x + skew + w, y, x + w, y + h, x, y + h, c);
}

// ---- Boot status (bottom quarter of the splash) ----
// Self-contained so a custom splash animation can drive it: draw your art, call
// bootStatusInit() once, then call bootStatusDraw() every animation frame until
// bootStatusDone() returns true. Move it by editing the BOOT_* constants.
#define BOOT_BAR_X  40
#define BOOT_BAR_W  240
#define BOOT_BAR_Y  430
#define BOOT_TXT_Y  454
static uint32_t    bootT0 = 0;
static float       bootDisp = 0;
static int         bootShownPct = -1;
static const char* bootShownMsg = nullptr;

static void bootStatusInit() {
  bootT0 = millis();
  bootDisp = 0;
  bootShownPct = -1;
  bootShownMsg = nullptr;
  tft.drawRect(BOOT_BAR_X, BOOT_BAR_Y, BOOT_BAR_W, 10, C_TRACK);
}

static bool bootStatusDone() {
  uint32_t el = millis() - bootT0;
  if (el < SPLASH_MS) return false;                       // always show the splash a minimum time
  return DEMO_MODE || totalFrames > 0 || el > BOOT_MAX_MS;
}

static void bootStatusDraw() {
  bool linked = DEMO_MODE || totalFrames > 0;
  bool timedOut = !linked && (millis() - bootT0) > BOOT_MAX_MS;

  const char* msg;
  uint16_t col;
  if (DEMO_MODE)       { msg = "DEMO MODE - SIMULATED DATA"; col = TFT_MAGENTA; }
  else if (linked)     { msg = (activeSrc == ASRC_KLINE) ? "K-LINE LINK ACTIVE" : "CAN LINK ACTIVE"; col = TFT_GREEN; }
  else if (timedOut)   { msg = "NO DATA SOURCE YET - STILL SEARCHING"; col = TFT_ORANGE; }
  else                 { msg = (const char*)bootMsg; col = TFT_WHITE; }

  // ease the bar toward the target
  float target = linked ? 100.0f : (float)bootPct;
  if (bootDisp < target) {
    float step = (target - bootDisp) * 0.12f;
    bootDisp += step < 0.6f ? 0.6f : step;
    if (bootDisp > target) bootDisp = target;
  }
  int pct = (int)bootDisp;
  if (pct != bootShownPct) {
    bootShownPct = pct;
    int w = ((BOOT_BAR_W - 4) * pct) / 100;
    tft.fillRect(BOOT_BAR_X + 2, BOOT_BAR_Y + 2, BOOT_BAR_W - 4, 6, C_BG);
    if (w > 0) tft.fillRect(BOOT_BAR_X + 2, BOOT_BAR_Y + 2, w, 6, C_ACCENT);
  }
  if (msg != bootShownMsg) {
    bootShownMsg = msg;
    tft.setTextDatum(MC_DATUM);
    tft.setTextPadding(300);                              // clears the previous (longer) text
    tft.setTextColor(col, C_BG);
    tft.drawString(msg, 160, BOOT_TXT_Y, 2);
    tft.setTextPadding(0);
  }
}

static void showSplash() {
  tft.fillScreen(C_BG);

  para(  0,  70, 250, 14, 30, C_ACCENT);
  para(  0,  92, 170,  6, 30, C_HDR);
  para( 70, 396, 250, 14, 30, C_ACCENT);
  para(150, 418, 170,  6, 30, C_HDR);

  tft.setTextDatum(MC_DATUM);
  tft.setTextPadding(0);

  tft.setFreeFont(&FreeSansBold24pt7b);
  tft.setTextSize(2);
  tft.setTextColor(TFT_WHITE, C_BG);
  tft.drawString("WRX", 160, 190);
  tft.setTextSize(1);

  tft.setFreeFont(&FreeSans12pt7b);
  tft.setTextColor(C_ACCENT, C_BG);
  tft.drawString("T E L E M E T R Y", 160, 262);

  tft.setTextColor(C_DIM, C_BG);
  tft.drawString(SRC_BUILD_LABEL, 160, 300, 2);

  // Boot status lives in the bottom quarter and is independent of the art above.
  bootStatusInit();
  while (!bootStatusDone()) { bootStatusDraw(); delay(20); }
  for (int i = 0; i < 25; i++) { bootStatusDraw(); delay(20); }   // let the bar settle
  delay(300);
}

// ---------------- Page 1: text rows ----------------
#define ROW_H 56
static const char* UNITS[S_COUNT] = {"mph", "rpm", "F", "psi", "psi", "%", "%", ""};
static char rowTxt[S_COUNT][12];
static uint16_t rowCol[S_COUNT];

static void drawTextStatic() {
  tft.setTextPadding(0);
  for (int i = 0; i < S_COUNT; i++) {
    int y = HDR_H + i * ROW_H;
    tft.drawFastHLine(0, y + ROW_H - 1, 320, C_TRACK);
    tft.setTextDatum(ML_DATUM);
    tft.setTextColor(C_ACCENT, C_BG);
    tft.drawString(SIGNALS[i].name, 10, y + ROW_H / 2, 2);
    tft.setTextDatum(MR_DATUM);
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString(UNITS[i], 314, y + ROW_H / 2 + 6, 2);
    rowTxt[i][0] = 0;
    rowCol[i] = 0;
  }
}

static void updateText() {
  static uint32_t last = 0;
  if (millis() - last < 60) return;
  last = millis();
  tft.setTextDatum(MR_DATUM);
  tft.setTextPadding(180);
  for (int i = 0; i < S_COUNT; i++) {
    Disp d = getDisp((SigIdx)i);
    if (strcmp(d.txt, rowTxt[i]) != 0 || d.color != rowCol[i]) {
      int y = HDR_H + i * ROW_H;
      tft.setTextColor(d.color, C_BG);
      tft.drawString(d.txt, 268, y + ROW_H / 2, 6);
      strcpy(rowTxt[i], d.txt);
      rowCol[i] = d.color;
    }
  }
  tft.setTextPadding(0);
}

// ---------------- Page 2: graphic ----------------
// Everything here is positioned in absolute screen pixels, measured from the 320x480
// background image (header strip removed, so nothing is offset any more).
// Each dynamic piece lives in a small sprite that is first re-filled from the background
// image, drawn on, then pushed opaque -- so the art stays intact and nothing flickers.
static bool gDirty = true;

struct Region { int x, y, w, h; };
static const Region RG_ARC = {   0,   0, 320, 250 };   // boost arc + header text
static const Region RG_VAL = { 138, 206, 140,  82 };   // red/black box (x137-279, y205-288)
static const Region RG_RPM = { 114, 321, 200,  38 };   // right of the "RPM" label
static const Region RG_AFR = { 114, 432, 200,  38 };   // right of the "AFR" label
static const Region RG_BAR = {  57, 364, 220,  52 };   // throttle + brake slots

// Boost arc: same center/radii as before. Start angle 50, end angle shortened from 310 to 292
// so the arc's end stops just short of the red/black box glow.
#define BOOST_A0 50
#define BOOST_A1 292
static const int BOX_CX = 208, BOX_CY = 246;           // center of the red/black box

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
static uint32_t keyOf(const Disp& d, float q) {
  return d.ok ? (uint32_t)(int32_t)lroundf(d.v / q) : 0x7FFFFFFFu;
}

// Refill a sprite with the matching patch of the background image.
static void restoreBg(TFT_eSprite& s, const Region& r) {
#if HAVE_GAUGE_BG
  for (int row = 0; row < r.h; row++)
    s.pushImage(0, row, r.w, 1, &BG_GAUGES[(r.y + row) * 320 + r.x]);
#else
  s.fillSprite(C_BG);
#endif
}

// Header text drawn straight over the background (no solid bar).
static void renderHeaderOverlay(TFT_eSprite& s, uint8_t st) {
  s.setTextPadding(0);
  s.setTextColor(TFT_WHITE);                 // single arg = transparent text background
  s.setTextDatum(ML_DATUM);
  s.drawString("GAUGES", 10, HDR_H / 2, 2);
  s.setTextDatum(MR_DATUM);
  s.drawString("2/2", 282, HDR_H / 2, 2);
  s.fillCircle(302, HDR_H / 2, 6, canColor(st));
}

static void renderGauge(const Disp& boost, uint8_t st) {
  TFT_eSprite& s = sprG;
  restoreBg(s, RG_ARC);

  // Arc angles: 0 = 6 o'clock, clockwise.
  const int cx = 160, cy = 150, r = 146, ir = 124;
  s.drawSmoothArc(cx, cy, r, ir, BOOST_A0, BOOST_A1, C_TRACK, C_BG);
  if (boost.ok) {
    float f = clamp01((boost.v - BOOST_MIN) / (BOOST_MAX - BOOST_MIN));
    int e = BOOST_A0 + (int)((BOOST_A1 - BOOST_A0) * f);
    if (e > BOOST_A0) s.drawSmoothArc(cx, cy, r, ir, BOOST_A0, e, TFT_YELLOW, C_BG);
  }
  renderHeaderOverlay(s, st);
}

// Pick the largest font that fits the box: 24pt bold first, smaller ones only if needed.
static void fitFont(TFT_eSprite& s, const char* txt, int maxW, int maxH) {
  static const GFXfont* const F[] = { &FreeSansBold24pt7b, &FreeSansBold18pt7b,
                                      &FreeSansBold12pt7b, &FreeSansBold9pt7b };
  for (const GFXfont* f : F) {
    s.setFreeFont(f);
    s.setTextSize(1);
    if (s.textWidth(txt) <= maxW && s.fontHeight() <= maxH) return;
  }
}

static void renderValue(const Disp& boost) {
  TFT_eSprite& s = sprV;
  restoreBg(s, RG_VAL);
  s.setTextDatum(MC_DATUM);
  s.setTextPadding(0);
  s.setTextColor(boost.ok ? TFT_WHITE : C_DIM);
  // 118 px keeps clear of the "Boost" tag that overlaps the box's lower-left corner
  fitFont(s, boost.txt, 118, 66);
  s.drawString(boost.txt, BOX_CX - RG_VAL.x, BOX_CY - RG_VAL.y);
}

// RPM / AFR: white value, left-aligned just right of the label baked into the background.
static void renderReadout(TFT_eSprite& s, const Region& r, const Disp& d) {
  restoreBg(s, r);
  s.setFreeFont(&FreeSansBold18pt7b);
  s.setTextSize(1);
  s.setTextDatum(ML_DATUM);
  s.setTextPadding(0);
  s.setTextColor(d.ok ? TFT_WHITE : C_DIM);
  s.drawString(d.txt, 0, r.h / 2);
}

// Bar slots in the background: fill band is 210 px wide starting at x=61, 9 px tall,
// white ticks at x=109/167/221 (2 px wide) that the fill must not hide.
static void bar(TFT_eSprite& s, int bandY, const Disp& d) {
  const int y = bandY - RG_BAR.y;
  if (d.ok) {
    int w = (int)(210 * clamp01(d.v / 100.0f));
    if (w > 0) s.fillRect(61 - RG_BAR.x, y, w, 9, d.color);
  }
  static const int TX[3] = { 109, 167, 221 };
  for (int i = 0; i < 3; i++) s.fillRect(TX[i] - RG_BAR.x, y + 1, 2, 11, TFT_WHITE);
}

static void renderBars(const Disp& thr, const Disp& brake) {
  restoreBg(sprB, RG_BAR);
  bar(sprB, 370, thr);     // top slot    (band y 370-378)
  bar(sprB, 398, brake);   // bottom slot (band y 398-406)
}

static void updateGraphic() {
  static uint32_t last = 0;
  static uint32_t kG = 0, kV = 0, kR = 0, kA = 0, kB = 0;
  if (millis() - last < 50) return;
  last = millis();
  if (!spritesOk) return;

  Disp boost = getDisp(S_BOOST), rpm = getDisp(S_RPM), afr = getDisp(S_AFR);
  Disp brake = getDisp(S_BRAKE), thr = getDisp(S_THROTTLE);
  uint8_t st = canState();

  uint32_t g = mix(keyOf(boost, 0.25f), st);
  uint32_t v = keyOf(boost, 0.1f);
  uint32_t r = keyOf(rpm, 10);
  uint32_t a = keyOf(afr, 0.1f);
  uint32_t b = mix(keyOf(brake, 1), keyOf(thr, 1));

  if (gDirty || g != kG) { kG = g; renderGauge(boost, st);                 sprG.pushSprite(RG_ARC.x, RG_ARC.y); }
  if (gDirty || v != kV) { kV = v; renderValue(boost);                     sprV.pushSprite(RG_VAL.x, RG_VAL.y); }
  if (gDirty || r != kR) { kR = r; renderReadout(sprR, RG_RPM, rpm);       sprR.pushSprite(RG_RPM.x, RG_RPM.y); }
  if (gDirty || a != kA) { kA = a; renderReadout(sprA, RG_AFR, afr);       sprA.pushSprite(RG_AFR.x, RG_AFR.y); }
  if (gDirty || b != kB) { kB = b; renderBars(thr, brake);                 sprB.pushSprite(RG_BAR.x, RG_BAR.y); }
  gDirty = false;
}

// ---------------- Page 3: CAN / K-line monitor (hidden) ----------------
#define MON_ROW_H 16
static void updateMon() {
  static uint32_t last = 0;
  if (millis() - last < 150) return;
  last = millis();

  char head[48];
  snprintf(head, sizeof head, "IDs:%d  frames:%lu", (int)monCount, (unsigned long)totalFrames);
  tft.setTextDatum(TL_DATUM);
  tft.setTextPadding(316);
  tft.setTextColor(TFT_YELLOW, C_BG);
  tft.drawString(head, 4, HDR_H + 2, 2);

  int rows = min((int)monCount, 26);
  for (int i = 0; i < rows; i++) {
    MonEntry e = mon[i];
    char line[64];
    int p = snprintf(line, sizeof line, "%03X %u ", (unsigned)e.id, e.dlc);
    for (int b = 0; b < e.dlc && b < 8; b++) p += snprintf(line + p, sizeof line - p, " %02X", e.data[b]);
    int y = HDR_H + 22 + i * MON_ROW_H;
    tft.setTextDatum(TL_DATUM);
    tft.setTextPadding(250);
    tft.setTextColor((millis() - e.lastMs) < 300 ? TFT_GREEN : C_DIM, C_BG);
    tft.drawString(line, 4, y, 2);
    char cnt[16];
    snprintf(cnt, sizeof cnt, "#%lu", (unsigned long)e.count);
    tft.setTextDatum(TR_DATUM);
    tft.setTextPadding(60);
    tft.drawString(cnt, 316, y, 2);
  }
  tft.setTextPadding(0);
}

// ---------------- Page switching / touch ----------------
static void setPage(Page p) {
  page = p;
  tft.fillScreen(C_BG);
  switch (p) {
    case PAGE_TEXT:
      drawHeader("DATA", "1/2");
      drawTextStatic();
      break;
    case PAGE_GRAPHIC:
#if HAVE_GAUGE_BG
      tft.setSwapBytes(GAUGE_BG_SWAP);
      tft.pushImage(0, 0, 320, 480, BG_GAUGES);
#endif
      gDirty = true;
      if (!spritesOk) {
        tft.setTextDatum(MC_DATUM);
        tft.setTextColor(TFT_RED, C_BG);
        tft.drawString("SPRITE ALLOC FAILED", 160, 240, 2);
      }
      break;
    case PAGE_MONITOR:
      drawHeader(activeSrc == ASRC_KLINE ? "K-LINE MONITOR" : "CAN MONITOR", "tap=exit");
      break;
  }
}

static void handleTouch() {
  static bool wasDown = false, longDone = false;
  static uint32_t pressStart = 0, lastDownMs = 0;
  uint16_t x, y;
  uint32_t now = millis();

  if (tft.getTouch(&x, &y)) lastDownMs = now;
  bool down = lastDownMs != 0 && (now - lastDownMs) < 80;   // debounce

  if (down) {
    if (!wasDown) { pressStart = now; longDone = false; }
    else if (!longDone && (now - pressStart) > LONG_PRESS_MS) {
      longDone = true;
      setPage(page == PAGE_MONITOR ? PAGE_TEXT : PAGE_MONITOR);
    }
    else if (wasDown && !longDone) {
    if (page == PAGE_MONITOR)      setPage(PAGE_TEXT);
    else if (page == PAGE_TEXT)    setPage(PAGE_GRAPHIC);
    else                           setPage(PAGE_TEXT);}
  }
  wasDown = down;
}

// ---------------- Arduino ----------------
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("boot: heap=%u psram=%u bg=%d\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getPsramSize(), HAVE_GAUGE_BG);
  Serial.println("tft.init...");
 // Serial.printf("pins MOSI=%d SCLK=%d MISO=%d CS=%d DC=%d\n",
 //               TFT_MOSI, TFT_SCLK, TFT_MISO, TFT_CS, TFT_DC);
  //SPIClass probe(FSPI);
  //bool ok = probe.begin(TFT_SCLK, TFT_MISO, TFT_MOSI, -1);
  //Serial.printf("probe.begin=%d bus=%p\n", ok, probe.bus());
  //probe.end();
  tft.init();
  Serial.println("tft.init done");
  tft.setRotation(0);            // portrait 320x480 (try 2 to flip 180 deg)
  tft.setTouch(calData);

  TFT_eSprite* all[] = { &sprG, &sprV, &sprR, &sprA, &sprB };
  for (TFT_eSprite* sp : all) { sp->setColorDepth(SPRITE_DEPTH); sp->setSwapBytes(GAUGE_BG_SWAP); }
  spritesOk = (sprG.createSprite(RG_ARC.w, RG_ARC.h) != nullptr) &&
              (sprV.createSprite(RG_VAL.w, RG_VAL.h) != nullptr) &&
              (sprR.createSprite(RG_RPM.w, RG_RPM.h) != nullptr) &&
              (sprA.createSprite(RG_AFR.w, RG_AFR.h) != nullptr) &&
              (sprB.createSprite(RG_BAR.w, RG_BAR.h) != nullptr);
  Serial.printf("sprites %s, heap=%u\n", spritesOk ? "ok" : "FAILED", (unsigned)ESP.getFreeHeap());
  if (!spritesOk) Serial.println("Sprite allocation failed - check PSRAM flags");

  if (!gforce.begin(tft)) { Serial.println("gforce.begin failed - check wiring: CS high, SA0 hard-tied"); }

#if DEMO_MODE
  bootSet("Demo mode - simulated data", 100);
#elif DATA_SOURCE == SRC_AUTO
  bootSet("Starting source detection...", 5);
  xTaskCreatePinnedToCore(sourceTask, "source", 6144, nullptr, 5, nullptr, 0);
#elif DATA_SOURCE == SRC_CAN
  activeSrc = ASRC_CAN;
  bootSet("Listening for CAN bus (listen-only)...", 30);
  if (canInit()) xTaskCreatePinnedToCore(canTask, "can", 4096, nullptr, 5, nullptr, 0);
  else bootSet("CAN driver failed to start", 0);
#else
  activeSrc = ASRC_KLINE;
  xTaskCreatePinnedToCore(klineTask, "kline", 6144, nullptr, 5, nullptr, 0);
#endif

  showSplash();
  setPage(PAGE_GRAPHIC);
  gforce.drawStatic();
  shiftleds.begin();
}

void loop() {
#if DEMO_MODE
  demoUpdate();
#endif
  handleTouch();
  updateHeader();
  switch (page) {
    case PAGE_TEXT:    updateText();    break;
    case PAGE_GRAPHIC: updateGraphic(); break;
    case PAGE_MONITOR: updateMon();     break;
  }
  if (page == PAGE_GRAPHIC) gforce.update();
  shiftleds.update();
  delay(10);
}
