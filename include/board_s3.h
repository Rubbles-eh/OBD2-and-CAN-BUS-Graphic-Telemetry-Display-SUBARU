#pragma once
// Board config: ESP32-S3 N16R8 dev board + 3.5" resistive TFT + external CAN transceiver
// (real target, env:esp32s3_wrx)


#define USER_SETUP_LOADED 1

// Controller: most 3.5" 480x320 boards are ST7796 or ILI9488. Use ONE.
#define ST7796_DRIVER
//#define ILI9488_DRIVER

// If colors look inverted, try enabling this:
//#define TFT_INVERSION_ON

// Native (rotation 0) size
#define TFT_WIDTH  320
#define TFT_HEIGHT 480

// --- TFT (FSPI default pins on the S3) ---
#define TFT_MISO 13
#define TFT_MOSI 11
#define TFT_SCLK 12
#define TFT_CS   10
#define TFT_DC   14
#define TFT_RST  -1
// Backlight: wire to 3V3, or define TFT_BL + TFT_BACKLIGHT_ON for GPIO control.

// TFT_eSPI 2.5.43 needs this on ESP32-S3 to use the SPI2 register base.
//#define USE_FSPI_PORT

// --- Touch (XPT2046 on the shared SPI bus) ---
#define TOUCH_CS 15

// If the screen stays blank on the S3, try enabling this:
#define USE_HSPI_PORT

// --- CAN transceiver (listen-only). Avoid GPIO 26-37 on N16R8 (flash/PSRAM). ---
#define CAN_TX_PIN 38
#define CAN_RX_PIN 39

// --- App options ---
#define DEMO_MODE    1    // 0 = real CAN, 1 = simulated data
#define SPRITE_DEPTH 16   // PSRAM available -> full 16-bit sprites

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
