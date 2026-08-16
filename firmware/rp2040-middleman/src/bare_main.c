// Minimal bring-up test: native USB device only (LED blink + a CDC "alive"
// ping). No host stack (PIO-USB or MAX3421E), no multicore, no mouse/report
// logic at all — isolates "does this RP2040 board boot and enumerate over
// USB at all" from anything in the MAX3421E host-shield bring-up.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "tusb.h"

static void dbg_printf(const char *fmt, ...) {
  char buf[128];
  va_list args;
  va_start(args, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  if (n <= 0) return;
  if (n > (int)sizeof(buf)) n = sizeof(buf);
  tud_cdc_write(buf, (uint32_t)n);
  tud_cdc_write_flush();
}

int main(void) {
  gpio_init(PICO_DEFAULT_LED_PIN);
  gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);

  tud_init(0);

  uint32_t last_blink_ms = 0;
  uint32_t last_print_ms = 0;
  bool led_on = false;
  uint32_t counter = 0;

  while (true) {
    tud_task();

    uint32_t now = to_ms_since_boot(get_absolute_time());

    if (now - last_blink_ms >= 250) {
      last_blink_ms = now;
      led_on = !led_on;
      gpio_put(PICO_DEFAULT_LED_PIN, led_on);
    }

    if (now - last_print_ms >= 1000) {
      last_print_ms = now;
      dbg_printf("[bare] alive=%lu mounted=%d\r\n", (unsigned long)counter++, tud_mounted());
    }
  }
}

// Required TinyUSB device HID callbacks (unused — no reports are ever sent
// from this bare test build, but usb_descriptors.c's shared HID interface
// still needs these linked).
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                                uint8_t *buffer, uint16_t reqlen) {
  (void)instance;
  (void)report_id;
  (void)report_type;
  (void)buffer;
  (void)reqlen;
  return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                            uint8_t const *buffer, uint16_t bufsize) {
  (void)instance;
  (void)report_id;
  (void)report_type;
  (void)buffer;
  (void)bufsize;
}
