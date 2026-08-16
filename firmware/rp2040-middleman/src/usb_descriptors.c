#include <string.h>

#include "pico/unique_id.h"
#include "tusb.h"
#include "usb_descriptors.h"

//--------------------------------------------------------------------+
// Device Descriptor
//--------------------------------------------------------------------+

// NOTE: 0xCafe is TinyUSB's shared placeholder VID for hobby/prototype
// builds (used by all pico-examples USB demos). Fixed identity — we no
// longer clone the physical mouse's own VID/PID/strings onto the PC-facing
// descriptor (removed: it gated tud_connect() behind a blocking identity
// fetch from the mouse with no timeout, which could leave the device never
// enumerating to the PC at all if that fetch stalled).
#define USB_VID 0xCafe
#define USB_PID 0x4005
#define USB_BCD 0x0200

static tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = USB_BCD,
    .bDeviceClass = 0x00,
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,

    .idVendor = USB_VID,
    .idProduct = USB_PID,
    .bcdDevice = 0x0100,

    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,

    .bNumConfigurations = 0x01};

uint8_t const *tud_descriptor_device_cb(void) { return (uint8_t const *)&desc_device; }

//--------------------------------------------------------------------+
// HID Report Descriptor — default is the boot-mouse layout (no report ID,
// buttons+x+y+wheel+pan as 8-bit fields); usbd_set_hid_report_descriptor()
// below can replace it with a real mouse's own, verbatim.
//--------------------------------------------------------------------+

#define HID_REPORT_DESC_MAX_LEN 512

static const uint8_t k_default_hid_report_desc[] = {TUD_HID_REPORT_DESC_MOUSE()};
static uint8_t g_hid_report_desc[HID_REPORT_DESC_MAX_LEN] = {TUD_HID_REPORT_DESC_MOUSE()};
static uint16_t g_hid_report_desc_len = sizeof(k_default_hid_report_desc);

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance) {
  (void)instance;
  return g_hid_report_desc;
}

//--------------------------------------------------------------------+
// Configuration Descriptor
//--------------------------------------------------------------------+

enum {
  ITF_NUM_HID,
  ITF_NUM_CDC,      // CDC comm interface (data interface is ITF_NUM_CDC + 1)
  ITF_NUM_CDC_DATA,
  ITF_NUM_TOTAL
};

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN + TUD_CDC_DESC_LEN)

#define EPNUM_HID        0x81
#define EPNUM_CDC_NOTIF  0x82
#define EPNUM_CDC_OUT    0x02
#define EPNUM_CDC_IN     0x83

// TUD_HID_DESCRIPTOR expands to: interface descriptor (9 bytes) + HID class
// descriptor (bLength, bDescriptorType, bcdHID(2), bCountryCode,
// bNumDescriptors, bDescriptorType, wDescriptorLength(2) = 9 bytes) +
// endpoint descriptor. wDescriptorLength sits 7 bytes into that HID class
// descriptor, which itself starts right after TUD_CONFIG_DESCRIPTOR's 9
// bytes and the HID interface descriptor's own 9 bytes — patched at runtime
// by usbd_set_hid_report_descriptor() below whenever the report descriptor's
// actual length changes.
#define HID_REPORT_LEN_OFFSET (TUD_CONFIG_DESC_LEN + 9 + 7)

static uint8_t desc_configuration[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),

    // full report protocol: itf_protocol = HID_ITF_PROTOCOL_NONE (no boot mouse clamp)
    TUD_HID_DESCRIPTOR(ITF_NUM_HID, 0, HID_ITF_PROTOCOL_NONE, sizeof(k_default_hid_report_desc), EPNUM_HID,
                        CFG_TUD_HID_EP_BUFSIZE, 1),

    // debug console
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 0, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, CFG_TUD_CDC_EP_BUFSIZE)};

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
  (void)index;
  return desc_configuration;
}

static void patch_hid_report_desc_len(uint16_t len) {
  desc_configuration[HID_REPORT_LEN_OFFSET] = (uint8_t)(len & 0xFF);
  desc_configuration[HID_REPORT_LEN_OFFSET + 1] = (uint8_t)(len >> 8);
}

bool usbd_set_hid_report_descriptor(const uint8_t *desc, uint16_t len) {
  if (!desc || len == 0 || len > HID_REPORT_DESC_MAX_LEN) return false;
  memcpy(g_hid_report_desc, desc, len);
  g_hid_report_desc_len = len;
  patch_hid_report_desc_len(len);
  return true;
}

//--------------------------------------------------------------------+
// String Descriptors
//--------------------------------------------------------------------+

enum {
  STRID_LANGID = 0,
  STRID_MANUFACTURER,
  STRID_PRODUCT,
  STRID_SERIAL,
};

char const *string_desc_arr[] = {
    (const char[]){0x09, 0x04}, // 0: English (0x0409)
    "themouse.app",             // 1: Manufacturer
    "Mouse Middleman",          // 2: Product
    NULL,                       // 3: Serial, filled from unique board ID
};

static uint16_t _desc_str[32 + 1];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
  (void)langid;
  size_t chr_count;

  switch (index) {
    case STRID_LANGID:
      memcpy(&_desc_str[1], string_desc_arr[0], 2);
      chr_count = 1;
      break;

    case STRID_SERIAL: {
      char id[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];
      pico_get_unique_board_id_string(id, sizeof(id));
      chr_count = strlen(id);
      for (size_t i = 0; i < chr_count; i++) _desc_str[1 + i] = id[i];
      break;
    }

    default:
      if (!(index < sizeof(string_desc_arr) / sizeof(string_desc_arr[0]))) return NULL;

      const char *str = string_desc_arr[index];
      chr_count = strlen(str);
      size_t const max_count = sizeof(_desc_str) / sizeof(_desc_str[0]) - 1;
      if (chr_count > max_count) chr_count = max_count;

      for (size_t i = 0; i < chr_count; i++) {
        _desc_str[1 + i] = str[i];
      }
      break;
  }

  _desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));

  return _desc_str;
}
