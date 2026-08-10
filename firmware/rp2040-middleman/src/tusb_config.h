#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#ifdef __cplusplus
extern "C" {
#endif

//--------------------------------------------------------------------
// COMMON CONFIGURATION
//--------------------------------------------------------------------

#define CFG_TUSB_OS OPT_OS_PICO

// Device stack: native USB (rhport0), presents to the PC as a HID mouse
#define CFG_TUD_ENABLED 1

// Host stack: PIO-USB (rhport1), reads the physical mouse
#define CFG_TUH_ENABLED     1
#define CFG_TUH_RPI_PIO_USB 1

#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif

#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN __attribute__((aligned(4)))
#endif

//--------------------------------------------------------------------
// DEVICE CONFIGURATION
//--------------------------------------------------------------------

#ifndef CFG_TUD_ENDPOINT0_SIZE
#define CFG_TUD_ENDPOINT0_SIZE 64
#endif

#define CFG_TUD_HID 1

// Report descriptor + report buffer are small (mouse only)
#define CFG_TUD_HID_EP_BUFSIZE 16

// CDC (virtual serial) — debug console only, temporary while bringing up
// support for host mice that don't use the boot-protocol report layout.
#define CFG_TUD_CDC             1
#define CFG_TUD_CDC_RX_BUFSIZE  256
#define CFG_TUD_CDC_TX_BUFSIZE  256
#define CFG_TUD_CDC_EP_BUFSIZE  64

//--------------------------------------------------------------------
// HOST CONFIGURATION
//--------------------------------------------------------------------

// Large enough to hold report descriptors from composite gaming mice (macro
// keys, RGB, vendor pages) — a too-small buffer makes TinyUSB skip fetching
// the descriptor entirely (config_driver_mount_complete with NULL/0), which
// would leave the report-layout parser in main.c with nothing to parse.
#define CFG_TUH_ENUMERATION_BUFSIZE 1024

#define CFG_TUH_HUB        1
#define CFG_TUH_DEVICE_MAX (CFG_TUH_HUB ? 4 : 1)

#define CFG_TUH_HID               4
#define CFG_TUH_HID_EPIN_BUFSIZE  64
#define CFG_TUH_HID_EPOUT_BUFSIZE 64

#ifdef __cplusplus
}
#endif

#endif /* _TUSB_CONFIG_H_ */
