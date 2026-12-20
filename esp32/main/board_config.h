// Board settings. Change these to match your board.

#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

#include "sdkconfig.h"

// Onboard LED. RGB means an addressable WS2812 LED (driven through
// the led_strip component); otherwise it is a plain LED on a GPIO.
#if CONFIG_IDF_TARGET_ESP32S3
#define LED_GPIO	48	// ESP32-S3-DevKitC-1 v1.0; v1.1 boards use 38
#define LED_IS_RGB	1
#elif CONFIG_IDF_TARGET_ESP32C3
#define LED_GPIO	8	// ESP32-C3-DevKitM-1 / DevKitC-02
#define LED_IS_RGB	1
#else
#define LED_GPIO	2	// classic ESP32 DevKit boards
#define LED_IS_RGB	0
#endif

#define LED_ACTIVE_HIGH	1	// plain LED: 0 if it lights when the pin is low

// RGB LED colour when on (0-255; kept dim, these LEDs are bright).
#define LED_RGB_R	0
#define LED_RGB_G	32
#define LED_RGB_B	0

// UART0 is wired to the board's USB-to-serial chip (the only USB port
// on a classic ESP32 DevKit, the "UART" port on S3/C3 DevKits).
// The firmware also listens on the chip's own USB port (USB Serial/JTAG)
// where there is one, so either port works.
#define LINK_UART_BAUD	115200

#endif
