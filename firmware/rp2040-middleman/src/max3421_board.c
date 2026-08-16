// SPI/GPIO glue between TinyUSB's MAX3421E host driver
// (portable/analog/max3421/hcd_max3421.c) and the RP2040 — see
// max3421_board.h for the pinout this targets. hcd_max3421.c declares
// tuh_max3421_spi_cs_api/spi_xfer_api/int_api as extern and calls them
// directly; there's no public prototype header for them, so the
// declarations here are this file's own contract with that driver.

#include "max3421_board.h"

#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "pico/stdlib.h"

#include "host/hcd.h"

#define MAX3421_SPI       spi1
#define MAX3421_PIN_MISO  8
#define MAX3421_PIN_SCK   10
#define MAX3421_PIN_MOSI  11
#define MAX3421_PIN_CS    14
#define MAX3421_PIN_INT   18
#define MAX3421_PIN_RST   27

// rhport is always 1 here (main.c calls tuh_init(1), matching the PIO-USB
// build) — there's only one physical host controller, so it's ignored.
extern void tuh_max3421_spi_cs_api(uint8_t rhport, bool active);
extern bool tuh_max3421_spi_xfer_api(uint8_t rhport, uint8_t const *tx_buf, uint8_t *rx_buf, size_t xfer_bytes);
extern void tuh_max3421_int_api(uint8_t rhport, bool enabled);

void tuh_max3421_spi_cs_api(uint8_t rhport, bool active) {
  (void)rhport;
  gpio_put(MAX3421_PIN_CS, !active);  // active low
}

bool tuh_max3421_spi_xfer_api(uint8_t rhport, uint8_t const *tx_buf, uint8_t *rx_buf, size_t xfer_bytes) {
  (void)rhport;
  if (tx_buf && rx_buf) {
    spi_write_read_blocking(MAX3421_SPI, tx_buf, rx_buf, xfer_bytes);
  } else if (tx_buf) {
    spi_write_blocking(MAX3421_SPI, tx_buf, xfer_bytes);
  } else if (rx_buf) {
    spi_read_blocking(MAX3421_SPI, 0xFF, rx_buf, xfer_bytes);
  }
  return true;
}

void tuh_max3421_int_api(uint8_t rhport, bool enabled) {
  (void)rhport;
  gpio_set_irq_enabled(MAX3421_PIN_INT, GPIO_IRQ_EDGE_FALL, enabled);
}

// Counts genuine GPIO-edge-triggered interrupts, separate from the polling
// fallback in hid_task() that calls hcd_int_handler() unconditionally on a
// timer — lets main.c report whether INT is actually wired and firing, vs.
// still being masked entirely by the poll.
static volatile uint32_t g_int_isr_count = 0;

uint32_t max3421_get_isr_count(void) { return g_int_isr_count; }

// MAX3421E's INT pin is open-drain, active low — runs on rhport1, matching
// every other call site in this firmware that talks to the physical mouse.
static void max3421_gpio_irq_handler(uint gpio, uint32_t events) {
  (void)events;
  if (gpio == MAX3421_PIN_INT) {
    g_int_isr_count++;
    hcd_int_handler(1, true);
  }
}

void max3421_board_init(void) {
  spi_init(MAX3421_SPI, 4000000);  // MAX3421E supports up to 26MHz; start conservative
  gpio_set_function(MAX3421_PIN_SCK, GPIO_FUNC_SPI);
  gpio_set_function(MAX3421_PIN_MOSI, GPIO_FUNC_SPI);
  gpio_set_function(MAX3421_PIN_MISO, GPIO_FUNC_SPI);

  gpio_init(MAX3421_PIN_CS);
  gpio_set_dir(MAX3421_PIN_CS, GPIO_OUT);
  gpio_put(MAX3421_PIN_CS, 1);  // idle deselected

  // Hardware reset pulse — the hcd_max3421 driver's own comment notes it
  // "does not seem to work without nRST pin signal" at boot, separate from
  // the USBCTL_CHIPRES soft reset hcd_init() issues over SPI afterward.
  gpio_init(MAX3421_PIN_RST);
  gpio_set_dir(MAX3421_PIN_RST, GPIO_OUT);
  gpio_put(MAX3421_PIN_RST, 0);
  sleep_ms(10);
  gpio_put(MAX3421_PIN_RST, 1);
  sleep_ms(5);

  gpio_init(MAX3421_PIN_INT);
  gpio_set_dir(MAX3421_PIN_INT, GPIO_IN);
  gpio_pull_up(MAX3421_PIN_INT);
  gpio_set_irq_enabled_with_callback(MAX3421_PIN_INT, GPIO_IRQ_EDGE_FALL, false, &max3421_gpio_irq_handler);
}
