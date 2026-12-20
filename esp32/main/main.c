// Toggles the onboard LED when the Mac sends a space (' ').
//
// The board answers "LED ON" or "LED OFF"; every other byte is ignored.
//
// It listens on UART0, which goes to the board's USB-to-serial chip,
// and, on chips that have one, on the chip's own USB port (USB
// Serial/JTAG), so it works whichever USB port the cable is in.

#include <stdbool.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "soc/soc_caps.h"

#include "board_config.h"

#if SOC_USB_SERIAL_JTAG_SUPPORTED
#include "driver/usb_serial_jtag.h"
#endif

#if LED_IS_RGB
#include "led_strip.h"
#endif

static const char* TAG = "led";

//
// LED
//

static SemaphoreHandle_t led_lock;	// both links can switch the LED
static bool led_on;

#if LED_IS_RGB
static led_strip_handle_t strip;
#endif

static void led_init(void)
{
#if LED_IS_RGB
    led_strip_config_t strip_config = {
	.strip_gpio_num = LED_GPIO,
	.max_leds = 1,
    };
    led_strip_rmt_config_t rmt_config = {
	.resolution_hz = 10 * 1000 * 1000,
    };

    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip_config, &rmt_config,
					     &strip));
    led_strip_clear(strip);
#else
    gpio_reset_pin(LED_GPIO);
    gpio_set_direction(LED_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(LED_GPIO, !LED_ACTIVE_HIGH);
#endif
}

static void led_set(bool on)
{
#if LED_IS_RGB
    if (on)
    {
	led_strip_set_pixel(strip, 0, LED_RGB_R, LED_RGB_G, LED_RGB_B);
	led_strip_refresh(strip);
    }
    else
	led_strip_clear(strip);
#else
    gpio_set_level(LED_GPIO, on == LED_ACTIVE_HIGH);
#endif
    led_on = on;
}

//
// Serial links
//

typedef struct
{
    const char*	name;
    int		(*read_byte)(uint8_t* c);	// blocks; returns 1 on success
    void	(*write)(const char* s);
} link_t;

static int uart_read_byte(uint8_t* c)
{
    return uart_read_bytes(UART_NUM_0, c, 1, portMAX_DELAY);
}

static void uart_write(const char* s)
{
    uart_write_bytes(UART_NUM_0, s, strlen(s));
}

static const link_t uart_link = { "uart", uart_read_byte, uart_write };

#if SOC_USB_SERIAL_JTAG_SUPPORTED
static int usb_read_byte(uint8_t* c)
{
    return usb_serial_jtag_read_bytes(c, 1, portMAX_DELAY);
}

static void usb_write(const char* s)
{
    // Short timeout: with no terminal open the data has nowhere to go.
    usb_serial_jtag_write_bytes(s, strlen(s), pdMS_TO_TICKS(20));
}

static const link_t usb_link = { "usb", usb_read_byte, usb_write };
#endif

static void handle_key(const link_t* link, char c)
{
    const char* reply;

    if (c != ' ')
	return;

    xSemaphoreTake(led_lock, portMAX_DELAY);
    led_set(!led_on);
    reply = led_on ? "LED ON\r\n" : "LED OFF\r\n";
    xSemaphoreGive(led_lock);

    link->write(reply);
}

static void link_task(void* arg)
{
    const link_t*	link = arg;
    uint8_t		c;

    for (;;)
    {
	if (link->read_byte(&c) == 1)
	    handle_key(link, (char)c);
    }
}

static void start_link(const link_t* link)
{
    xTaskCreate(link_task, link->name, 3072, (void*)link, 5, NULL);
}

void app_main(void)
{
    uart_config_t uart_config = {
	.baud_rate = LINK_UART_BAUD,
	.data_bits = UART_DATA_8_BITS,
	.parity = UART_PARITY_DISABLE,
	.stop_bits = UART_STOP_BITS_1,
	.flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
	.source_clk = UART_SCLK_DEFAULT,
    };

    led_lock = xSemaphoreCreateMutex();
    led_init();

    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_0, &uart_config));
    start_link(&uart_link);

#if SOC_USB_SERIAL_JTAG_SUPPORTED
    usb_serial_jtag_driver_config_t usb_config =
	USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();

    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb_config));
    start_link(&usb_link);
#endif

    ESP_LOGI(TAG, "ready, LED on GPIO %d: send a space to toggle it",
	     LED_GPIO);
}
