// Board glue for the MAX3421E USB host shield (Mini USB Host Shield 2.0),
// used as the rhport1 host backend instead of PIO-USB when built as
// mouse_middleman_max3421 — see CMakeLists.txt and tusb_config.h.
//
// Pinout (plain Pico/RP2040):
//   MISO = GP8, SCK = GP10, MOSI = GP11   (SPI1 hardware group)
//   CS   = GP14   (software-driven, active low)
//   INT  = GP18   (GPIO IRQ, active low / falling edge)
//   RST  = GP27   (software-driven, active low — the MAX3421E hcd driver
//                  does not reliably come up without a hardware reset pulse
//                  on nRST at boot, separate from its own register-level
//                  soft reset)
//   Power -> Pico 3V3(OUT) pin 36, NOT VBUS — this shield's power pin is
//            3.3V-only (no onboard 5V regulator); feeding it 5V risks
//            damaging the MAX3421E. The Type-A connector's own VBUS (to
//            power a connected mouse) is a separate concern, fed via a
//            trace-cut/5V-jumper mod straight to the connector.
#ifndef MAX3421_BOARD_H_
#define MAX3421_BOARD_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Configures SPI1 + CS/INT/RST GPIOs and pulses nRST. Must run before
// tuh_init(1) — hcd_init() talks to the chip over SPI immediately.
void max3421_board_init(void);

// Count of genuine GPIO-edge-triggered interrupts serviced so far — 0 means
// INT has never actually fired, even if the polling fallback in hid_task()
// is making things work anyway.
uint32_t max3421_get_isr_count(void);

#ifdef __cplusplus
}
#endif

#endif  // MAX3421_BOARD_H_
