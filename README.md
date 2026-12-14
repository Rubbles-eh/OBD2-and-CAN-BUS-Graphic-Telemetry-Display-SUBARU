# OBD2 and CAN-BUS Graphic Telemetry Display BETA
This is a work-in-progress graphical display that shows live OBD2 data pulled from k-line or CAN-bus from a standard OBD2 port. **WORK IN PROGRESS, SOME FEATURES REQUIRE ADDITIONAL DATA i.e. MANUFACTURER SPECIFIC CAN MESSAGES/DBC FILES**

![screenshot_examples](docs/screenshots/screenshot_both.png)


# WORKING

-Graphical display of BOOST/VAC, THROTTLE input, AFR, lateral GFORCE and brake/accel, and RPM on page 1

-Text based display of SPEED, RPM, BOOST/VAC, and AFR on page 2, along with OIL PRSSURE and COOLANT TEMP, and CEL warning lights

-Page 2 also will display confirmed DTC's (up to 6) when CEL is triggered

-Page 3m (hidden, access with long touch press) will red out basic bus message data)

-Integrated hardware shift lights, configurable through code (written in C++)

-Connection to drive an external auxiliary shift light

-Graphics are currently themed for Subaru WRX although k-line data can be used with any OBD2 vehicle supporting K-line

# In-Progress

-Generic graphics for page 1 and the boot splash screen

-Means of adding different Manufacturer DBC files/messages for the CAN-bus module to read data from

# Potential implementation

-OTA updating of themes

-SD updating/storage of DBC files

-Including pre-rendered themes and splash screens

# Required Hardware

-ESP32-S3 n16r8 dev board

-3.5" TFT resistive touch display (ST8896 driver)

-CAN-BUS transiever (CJMCU MCP2551 ic using ESP TWAI bus, NOT SPI)

-K-line transiever (12v)*

-Logic level shifter (3.3v-5v)

-LED's x3 (green, yellow, red)

-Dupont connectors (male + female, various sizes) OR female USB 2.0 type-C connectors (4pin)

-Heat-set inserts

-M3 allen head screws

