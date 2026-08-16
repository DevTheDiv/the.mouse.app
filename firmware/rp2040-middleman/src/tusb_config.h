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

// Host stack (rhport1), reads the physical mouse — either PIO-USB (default
// build) or a MAX3421E USB host shield over SPI (MOUSE_MIDDLEMAN_HOST_MAX3421,
// set by the mouse_middleman_max3421 CMake target). See src/max3421_board.h.
// MOUSE_MIDDLEMAN_BARE (mouse_middleman_bare target) disables the host stack
// entirely — device-side-only bring-up test, no PIO-USB or MAX3421E code at
// all, to isolate USB/board bring-up from anything host-stack-related.
#if MOUSE_MIDDLEMAN_BARE
#define CFG_TUH_ENABLED 0
#else
#define CFG_TUH_ENABLED 1
#if MOUSE_MIDDLEMAN_HOST_MAX3421
#define CFG_TUH_MAX3421 1
#else
#define CFG_TUH_RPI_PIO_USB 1
#endif
#endif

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

// Sized to match CFG_TUH_HID_EPIN_BUFSIZE (the host-side report buffer) —
// device-side reports are now the real mouse's own report bytes relayed
// through (see usbd_set_hid_report_descriptor()), not just the small fixed
// boot-mouse shape, so this needs to hold whatever the largest real report
// is, plus one byte for a prepended report ID.
#define CFG_TUD_HID_EP_BUFSIZE 64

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
