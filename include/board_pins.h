#pragma once

// Hardware pin definitions for Waveshare ESP32-S3-ePaper-1.54 (V2: ESP32-S3-PICO-1-N8R8)
// Reference: https://docs.waveshare.com/ESP32-S3-ePaper-1.54

namespace BoardPins {

// ---- Power & Battery Management ----
// IMPORTANT: Drive BAT_CONTROL HIGH early in setup() so the board stays powered
// when running on the lithium battery after releasing the PWR button.
constexpr int BAT_CONTROL = 17;  // Power latch output (HIGH = keep power on)
constexpr int BAT_ADC     = 4;   // Battery voltage divider ADC (VBAT = VADC * 2)
constexpr int PWR_BUTTON  = 18;  // Side PWR button / BAT_KEY (active low)
constexpr int BOOT_BUTTON = 0;   // Side BOOT button (active low, strapping pin)

// ---- MicroSD (TF) Card Slot (1-bit SDMMC mode) ----
constexpr int SD_CLK      = 39;  // SDMMC CLK
constexpr int SD_CMD      = 41;  // SDMMC CMD (labeled SD_MOSI on Waveshare docs)
constexpr int SD_D0       = 40;  // SDMMC D0  (labeled SD_MISO on Waveshare docs)

// ---- 1.54" e-Paper Display (200x200 SPI) ----
constexpr int EPD_PWR_EN  = 6;   // EPD 3V3 power enable
constexpr int EPD_BUSY    = 8;
constexpr int EPD_RST     = 9;
constexpr int EPD_DC      = 10;
constexpr int EPD_CS      = 11;
constexpr int EPD_SCLK    = 12;
constexpr int EPD_MOSI    = 13;  // EPD_SDI

// ---- Touch Controller (Touch variant only, FT6336 over I2C) ----
constexpr int EPD_TP_RST  = 7;
constexpr int EPD_TP_INT  = 21;

// ---- Shared I2C Bus (PCF85063 RTC, SHTC3 Temp/Humidity, Touch) ----
constexpr int I2C_SDA     = 47;
constexpr int I2C_SCL     = 48;
constexpr int RTC_INT     = 5;

// ---- Expansion Header Safe GPIOs (for future external buttons) ----
// GPIO1, GPIO2, GPIO3 are exposed on the 2x6 2.54mm header with no boot/USB conflicts.
constexpr int EXT_IO1     = 1;
constexpr int EXT_IO2     = 2;
constexpr int EXT_IO3     = 3;

}  // namespace BoardPins
