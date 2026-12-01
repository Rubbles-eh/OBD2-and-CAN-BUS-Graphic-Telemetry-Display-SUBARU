#pragma once
// ============================================================================
// gforce.h - g-force "dot" for the boost-arc gauge page
// BMI160 over I2C (raw register access, no library), TFT_eSPI, patch redraw.
// No background image: the area is drawn as plain guides on GF_BG_COLOR.
// ============================================================================
#include <Arduino.h>
#include <Wire.h>
#include <TFT_eSPI.h>
#include "bg_gauges.h"   // optional: background image for the boost-arc gauge page
// ---------------- Hardware ----------------
#define GF_I2C_SDA         8        // CYD CN1 connector (SDA=27, SCL=22). Change for the S3.
#define GF_I2C_SCL         9
#define GF_I2C_FREQ       400000
#define GF_BMI160_ADDR    0x69      // SA0 high. Falls back to 0x68 if 0x69 doesn't answer.
                                    // Tie CS high (I2C mode) and SA0 hard high/low - never float them.

// ---------------- Geometry (pixels) - SET THESE FROM YOUR BOOST ARC ----------------
#define GF_CX             160       // centre of the circular area inside the boost arc
#define GF_CY             130
#define GF_AREA_DIAMETER  150       // inner diameter of the circular area inside the arc
#define GF_BOUNDARY_SCALE 1.0f     // <<< the scale knob: fraction of the area the dot may travel in
#define GF_DOT_RADIUS     6
#define GF_DOT_OUTLINE    (GF_DOT_RADIUS + 3)
#define GF_FULL_SCALE_G   1.0f      // g that puts the dot on the boundary

// Tiles are clamped to this square around the dot's circle so a tile never spills onto the boost arc ring
// or the boost value box (that spill wiped them until their own sprite was next pushed).
#define GF_BOX_HALF      ((int)(GF_AREA_DIAMETER * GF_BOUNDARY_SCALE * 0.5f) + 5)
#define GF_BOX_X0        (GF_CX - GF_BOX_HALF)
#define GF_BOX_Y0        (GF_CY - GF_BOX_HALF)
#define GF_BOX_X1        (GF_CX + GF_BOX_HALF)
#define GF_BOX_Y1        (GF_CY + GF_BOX_HALF)

#define GF_BG_W          320
#define GF_BG_H          240
#define GF_PATCH         64          // sprite tile size (px) - the "patch size" knob
#define GF_TAIL_LEN      10          // number of trail points (0-1 = effectively no tail)
#define GF_TAIL_COLOR    0x2000      // dark red the tail fades from
// ---------------- Colours ----------------
#define GF_BG_COLOR       TFT_BLACK
#define GF_GUIDE_COLOR    0x4208    // dark grey
#define GF_DOT_COLOR      TFT_RED
#define BG_GAUGES         bg_gauges  // name of the gauges-page background array (see main.cpp)
// ---------------- Orientation ----------------
// Sensor axis index: 0=X 1=Y 2=Z. Flip a sign if the dot moves the wrong way.
// Dot follows the car's acceleration vector: accelerating = up, right turn = right.
#define GF_AXIS_LAT       0
#define GF_AXIS_LON       1
#define GF_SIGN_LAT       (+1)
#define GF_SIGN_LON       (+1)

// ---------------- Tuning ----------------
#define GF_UPDATE_MS      25        // ~40 Hz
#define GF_FILTER_ALPHA   0.18f     // low-pass: lower = smoother/slower
#define GF_ZERO_SAMPLES   100       // samples averaged by zero()

class GForce {
public:
  bool begin(TFT_eSPI& tft) {
    _tft = &tft;
    Wire.begin(GF_I2C_SDA, GF_I2C_SCL, GF_I2C_FREQ);

    _addr = GF_BMI160_ADDR;
    if (!chipOk()) {
      _addr = (GF_BMI160_ADDR == 0x69) ? 0x68 : 0x69;
      if (!chipOk()) return false;
    }

    write8(0x7E, 0x11);             // accel -> normal mode
    delay(60);
    write8(0x40, 0x28);             // ACC_CONF: 100 Hz, normal filter
    //write8(0x41, 0x05);             // ACC_RANGE: +/-4 g  (8192 LSB/g)
    write8(0x41, 0x03);             // ACC_RANGE: +/-2 g  (16384 LSB/g) - more sensitive, less range
    // Gyro left in suspend - not needed for the dot. For gyro: write8(0x7E,0x15); delay(100);

   _patch = new TFT_eSprite(&tft);
   _patch->setColorDepth(16);
   _patch->createSprite(GF_PATCH, GF_PATCH);
   _patch->setSwapBytes(true);   // match however bg_gauges is drawn on the tft
   
   _ok = true;
    zero();
    return true;
  }

  // Re-zero (car stationary, level). Call at boot or from a touch/long-press.
  void zero() {
    float sum[3] = {0, 0, 0};
    int n = 0;
    for (int i = 0; i < GF_ZERO_SAMPLES; i++) {
      float a[3];
      if (readAccel(a)) { for (int k = 0; k < 3; k++) sum[k] += a[k]; n++; }
      delay(10);
    }
    if (n) for (int k = 0; k < 3; k++) _off[k] = sum[k] / n;
    _fLat = _fLon = 0;
  }

  // Draw the static guides once, after the rest of the page has been drawn.
  void drawStatic() {
    drawDot();
  }

  // Call every loop while the gauge page is showing.
  void update() {
    if (!_ok) return;
    uint32_t now = millis();
    if (now - _last < GF_UPDATE_MS) return;
    _last = now;

    float a[3];
    if (!readAccel(a)) return;
    float lat = GF_SIGN_LAT * (a[GF_AXIS_LAT] - _off[GF_AXIS_LAT]);
    float lon = GF_SIGN_LON * (a[GF_AXIS_LON] - _off[GF_AXIS_LON]);

    _fLat += GF_FILTER_ALPHA * (lat - _fLat);
    _fLon += GF_FILTER_ALPHA * (lon - _fLon);

    drawDot();
  }

  float lateralG()      const { return _fLat; }
  float longitudinalG() const { return _fLon; }

private:
  TFT_eSprite* _patch = nullptr;
  TFT_eSPI*    _tft = nullptr;
  uint8_t  _addr = GF_BMI160_ADDR;
  bool     _ok = false, _hasOld = false;
  float    _off[3] = {0, 0, 0};
  float    _fLat = 0, _fLon = 0;
  uint32_t _last = 0;

  int _tx[GF_TAIL_LEN > 1 ? GF_TAIL_LEN : 2];
  int _ty[GF_TAIL_LEN > 1 ? GF_TAIL_LEN : 2];
  int _head = 0;
  int _bx0 = 0, _by0 = 0, _bx1 = 0, _by1 = 0;   // previous frame's dirty box

  static constexpr int N = (GF_TAIL_LEN > 1 ? GF_TAIL_LEN : 2);

  static float maxTravel() {
    return (GF_AREA_DIAMETER * GF_BOUNDARY_SCALE) * 0.5f - GF_DOT_RADIUS;
  }

  void drawDot() {
    float k = maxTravel() / GF_FULL_SCALE_G;
    float px = _fLat * k;
    float py = -_fLon * k;
    float mag = sqrtf(px * px + py * py);
    float lim = maxTravel();
    if (mag > lim) { px *= lim / mag; py *= lim / mag; }
    int x = GF_CX + (int)roundf(px);
    int y = GF_CY + (int)roundf(py);

    if (!_hasOld) {
      for (int i = 0; i < N; i++) { _tx[i] = x; _ty[i] = y; }
      _head = N - 1;
    } else {
      _head = (_head + 1) % N;
      _tx[_head] = x; _ty[_head] = y;
    }

    // bounding box of the whole tail
    const int m = GF_DOT_RADIUS + 2;
    int x0 = 9999, y0 = 9999, x1 = -9999, y1 = -9999;
    for (int i = 0; i < N; i++) {
      x0 = min(x0, _tx[i] - m); x1 = max(x1, _tx[i] + m);
      y0 = min(y0, _ty[i] - m); y1 = max(y1, _ty[i] + m);
    }
    int nx0 = x0, ny0 = y0, nx1 = x1, ny1 = y1;
    if (_hasOld) {                       // union with last frame so the old tail is erased
      x0 = min(x0, _bx0); y0 = min(y0, _by0);
      x1 = max(x1, _bx1); y1 = max(y1, _by1);
    }
    _bx0 = nx0; _by0 = ny0; _bx1 = nx1; _by1 = ny1;
    _hasOld = true;

    x0 = max(x0, 0); y0 = max(y0, 0);
    x1 = min(x1, GF_BG_W - 1); y1 = min(y1, GF_BG_H - 1);
    redrawRect(x0, y0, x1, y1);
  }

  // Redraw a screen rectangle in PATCH-sized tiles (always: background + tail + dot).
  void redrawRect(int x0, int y0, int x1, int y1) {
    if (!_patch) return;
    for (int ty = y0; ty <= y1; ty += GF_PATCH) {
      for (int tx = x0; tx <= x1; tx += GF_PATCH) {
        int ox = constrain(tx, GF_BOX_X0, GF_BOX_X1 - GF_PATCH);   // keep tile inside the dot's box
        int oy = constrain(ty, GF_BOX_Y0, GF_BOX_Y1 - GF_PATCH);
        renderTile(ox, oy);
      }
    }
  }

  void renderTile(int ox, int oy) {
    // 1) background from the page image
    for (int row = 0; row < GF_PATCH; row++) {
      _patch->pushImage(0, row, GF_PATCH, 1,
                        (uint16_t*)&BG_GAUGES[(oy + row) * GF_BG_W + ox]);
    }
    // 2) tail, oldest -> newest, growing + brightening
    int px = 0, py = 0;
    for (int i = 0; i < N; i++) {
      int idx = (_head + 1 + i) % N;
      float f = (i + 1) / (float)N;
      int r = max(1, (int)roundf(GF_DOT_RADIUS * f));
      uint16_t col = _patch->alphaBlend((uint8_t)(255 * f), GF_DOT_COLOR, GF_TAIL_COLOR);
      int cx = _tx[idx] - ox, cy = _ty[idx] - oy;
      if (i > 0) {                                   // fill the gap to the previous point
        int dx = cx - px, dy = cy - py;
        int steps = max(abs(dx), abs(dy)) / max(1, r);
        for (int s = 1; s < steps; s++)
          _patch->fillCircle(px + dx * s / steps, py + dy * s / steps, r, col);
      }
      _patch->fillCircle(cx, cy, r, col);
      px = cx; py = cy;
    }
    // 3) head dot in full colour
    _patch->fillCircle(_tx[_head] - ox, _ty[_head] - oy, GF_DOT_OUTLINE, TFT_BLACK);
    _patch->fillCircle(_tx[_head] - ox, _ty[_head] - oy, GF_DOT_RADIUS, GF_DOT_COLOR);
    _patch->pushSprite(ox, oy);
  }
  

  // ---- BMI160 ----
  bool write8(uint8_t reg, uint8_t val) {
    Wire.beginTransmission(_addr);
    Wire.write(reg);
    Wire.write(val);
    return Wire.endTransmission() == 0;
  }

  bool readRegs(uint8_t reg, uint8_t* buf, size_t n) {
    Wire.beginTransmission(_addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return false;
    if (Wire.requestFrom((int)_addr, (int)n) != (int)n) return false;
    for (size_t i = 0; i < n; i++) buf[i] = Wire.read();
    return true;
  }

  bool chipOk() {
    uint8_t id = 0;
    return readRegs(0x00, &id, 1) && id == 0xD1;
  }

  // Accel in g, sensor axes
  bool readAccel(float out[3]) {
    uint8_t b[6];
    if (!readRegs(0x12, b, 6)) return false;
    const float lsb = 16384.0f;                        // +/-2 g
    out[0] = (int16_t)((b[1] << 8) | b[0]) / lsb;
    out[1] = (int16_t)((b[3] << 8) | b[2]) / lsb;
    out[2] = (int16_t)((b[5] << 8) | b[4]) / lsb;
    return true;
  }
};
