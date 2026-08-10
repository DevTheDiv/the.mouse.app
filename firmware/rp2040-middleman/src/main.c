// Single RP2040, dual USB role:
//   - roothub port0 (native USB)  -> TinyUSB device stack, presents as a HID mouse to the PC
//   - roothub port1 (PIO-USB)     -> TinyUSB host stack, reads the physical mouse
//
// Bare passthrough is confirmed working end-to-end. XY sensitivity, Accel
// Curve, Angle Correction, and Angle Snapping are all applied to forwarded
// reports, pushed live from the.mouse.app over the CDC control channel —
// see protocol.h. Randomizer is explicitly out of scope (see project
// memory project_rp2040_hardware_middleman: it's a live random walk, not a
// static push).
//
// The host side negotiates Report Protocol (not Boot Protocol) and parses
// each mounted mouse's actual HID report descriptor at mount time (see
// "Generic HID mouse report layout" below) to locate buttons/X/Y/wheel/pan
// wherever that specific mouse puts them, instead of assuming the 3-byte
// boot-mouse layout. Boot Protocol was tried first and confirmed working
// for movement/buttons, but many mice truncate wheel data out of their
// boot-protocol report entirely — see DEBUG_SESSION_NOTES.md.

#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"

#include "pio_usb.h"
#include "tusb.h"

#include "protocol.h"
#include "usb_descriptors.h"

// buttons/accel_*_q8 are latched state (most recent value wins); x/y/wheel/pan
// are deltas accumulated since hid_task() last consumed them (zeroed there),
// since a mouse can split fields (e.g. wheel) across multiple physical
// reports between two hid_task() ticks — see tuh_hid_report_received_cb().
typedef struct {
  uint8_t buttons;
  int8_t x;
  int8_t y;
  int8_t wheel;
  int8_t pan;
  int16_t accel_x_q8; // accel curve multiplier for this report, Q8.8 (256 = 1.0x)
  int16_t accel_y_q8;
  bool pending;
} mouse_state_t;

static mouse_state_t g_mouse;
static critical_section_t g_mouse_lock;

// Onboard-LED diagnostic, since there's no serial console wired up yet:
//   off    -> PIO-USB host has not seen any device mount
//   blink  -> a device mounted, but its HID interface isn't a boot-mouse-
//             capable interface (bInterfaceProtocol != mouse)
//   solid  -> a mouse interface mounted (reports should be flowing)
typedef enum { LINK_NONE, LINK_MOUNTED_OTHER, LINK_MOUNTED_MOUSE } link_state_t;
static volatile link_state_t g_link_state = LINK_NONE;

// A physical mouse can expose multiple HID interfaces (e.g. a second
// "keyboard" interface for macro/DPI buttons) — track which specific
// (dev_addr, instance) is the mouse interface so a sibling interface's
// mount/unmount doesn't clobber g_link_state.
static uint8_t g_mouse_dev_addr = 0xFF;
static uint8_t g_mouse_instance = 0xFF;

//--------------------------------------------------------------------+
// Debug console (CDC) — temporary, for inspecting the physical mouse's
// actual HID report descriptor / raw reports since we don't yet know
// its layout. Safe to call from either core; CDC writes here are for
// bring-up only, not part of the eventual product firmware.
//--------------------------------------------------------------------+

static void dbg_printf(const char *fmt, ...) {
  char buf[256];
  va_list args;
  va_start(args, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  if (n <= 0) return;
  if (n > (int)sizeof(buf)) n = sizeof(buf);
  tud_cdc_write(buf, (uint32_t)n);
  tud_cdc_write_flush();
}

static void dbg_hex_dump(uint8_t const *data, uint16_t len) {
  uint16_t cap = len > 160 ? 160 : len;
  for (uint16_t i = 0; i < cap; i++) {
    dbg_printf("%02X ", data[i]);
  }
  dbg_printf("\r\n");
}

//--------------------------------------------------------------------+
// Config-push protocol (CDC control channel) — see protocol.h for the
// wire format. Runs on core0, driven from the main loop alongside
// hid_task()/led_task(). Binary frames share the CDC stream with the
// ASCII dbg_printf() output above; the parser resyncs on any malformed
// frame instead of assuming clean framing.
//--------------------------------------------------------------------+

// Start/Stop from the Dashboard. Defaults inactive (pure passthrough) —
// see protocol.h. Read on both cores, gates the entire transform pipeline.
static volatile bool g_active = false;

// Sensitivity ratios, Q8.8 fixed-point (256 == 1.0x). Defaults to unity
// until a SET_XY_SENS frame arrives.
static volatile int16_t g_x_ratio_q8 = 256;
static volatile int16_t g_y_ratio_q8 = 256;

// Accel curve config + LUTs, pushed via SET_ACCEL_CONFIG / SET_ACCEL_LUT_CHUNK.
// Written on core0 (cdc_task), read on core1 (per-report lookup in
// tuh_hid_report_received_cb) — deliberately unlocked: a config push
// mid-flight may blend a few reports' worth of old/new LUT entries, which
// is harmless since indices are always clamped and any array slot holds a
// valid Q8.8 value. Mirrors ACCEL_LUT_SIZE/ACCEL_MAX_SPEED/ACCEL_MULTI in
// themouseapp.cpp — direct bucket-index lookup, no interpolation.
static volatile bool g_accel_enabled = false;
static volatile bool g_accel_multi = false;
static volatile float g_accel_max_speed = 1500.0f;
static volatile uint16_t g_mouse_dpi = 800;
static int16_t g_accel_lut_x[PROTO_ACCEL_LUT_SIZE];
static int16_t g_accel_lut_y[PROTO_ACCEL_LUT_SIZE];

// Angle correction: device computes cos/sin once per SET_ANGLE push, not
// per-report. Mirrors themouseapp.cpp's step 0 (rotates the raw delta
// first, before accel/sens scaling).
static volatile bool g_angle_enabled = false;
static volatile float g_angle_cos = 1.0f;
static volatile float g_angle_sin = 0.0f;

// Angle snapping: single enabled/threshold pair drives both the pre-scale
// (core1, EMA-direction) and post-scale (core0, magnitude-preserving) hard
// locks, matching themouseapp.cpp's two snap passes.
static volatile bool g_snap_enabled = false;
static volatile float g_snap_threshold = 0.0f;

#define PROTO_PI 3.14159265358979323846f

typedef enum { PS_SYNC, PS_CMD, PS_LEN_LO, PS_LEN_HI, PS_PAYLOAD, PS_CHECKSUM } parse_state_t;

static parse_state_t g_ps = PS_SYNC;
static uint8_t g_frame_cmd;
static uint16_t g_frame_len;
static uint16_t g_frame_idx;
static uint8_t g_frame_payload[PROTO_MAX_PAYLOAD];
static uint8_t g_checksum_acc;

static void proto_send_frame(uint8_t cmd, const uint8_t *payload, uint16_t len) {
  uint8_t header[4] = {PROTO_SYNC, cmd, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8)};
  uint8_t checksum = cmd + header[2] + header[3];
  tud_cdc_write(header, sizeof(header));
  if (payload && len > 0) {
    tud_cdc_write(payload, len);
    for (uint16_t i = 0; i < len; i++) checksum += payload[i];
  }
  checksum = (uint8_t)(0 - checksum);
  tud_cdc_write(&checksum, 1);
  tud_cdc_write_flush();
}

static void proto_send_ack(uint8_t cmd) {
  proto_send_frame(PROTO_CMD_ACK, &cmd, 1);
}

static void proto_send_nack(uint8_t cmd, uint8_t reason) {
  uint8_t payload[2] = {cmd, reason};
  proto_send_frame(PROTO_CMD_NACK, payload, 2);
}

static void proto_handle_frame(uint8_t cmd, const uint8_t *payload, uint16_t len) {
  switch (cmd) {
    case PROTO_CMD_IDENTIFY_REQ: {
      uint8_t resp[PROTO_IDENTIFY_MAGIC_LEN + 3];
      memcpy(resp, PROTO_IDENTIFY_MAGIC, PROTO_IDENTIFY_MAGIC_LEN);
      resp[PROTO_IDENTIFY_MAGIC_LEN + 0] = PROTO_FW_VERSION_MAJOR;
      resp[PROTO_IDENTIFY_MAGIC_LEN + 1] = PROTO_FW_VERSION_MINOR;
      resp[PROTO_IDENTIFY_MAGIC_LEN + 2] = PROTO_FW_VERSION_PATCH;
      proto_send_frame(PROTO_CMD_IDENTIFY_RESP, resp, sizeof(resp));
      break;
    }

    case PROTO_CMD_SET_XY_SENS: {
      if (len != 4) {
        proto_send_nack(cmd, PROTO_NACK_BAD_LEN);
        break;
      }
      int16_t x_q8 = (int16_t)(payload[0] | (payload[1] << 8));
      int16_t y_q8 = (int16_t)(payload[2] | (payload[3] << 8));
      g_x_ratio_q8 = x_q8;
      g_y_ratio_q8 = y_q8;
      proto_send_ack(cmd);
      break;
    }

    case PROTO_CMD_SET_ACCEL_CONFIG: {
      if (len != 8) {
        proto_send_nack(cmd, PROTO_NACK_BAD_LEN);
        break;
      }
      g_accel_enabled = payload[0] != 0;
      g_accel_multi = payload[1] != 0;
      float max_speed;
      memcpy(&max_speed, &payload[2], sizeof(float));
      g_accel_max_speed = max_speed;
      g_mouse_dpi = (uint16_t)(payload[6] | (payload[7] << 8));
      proto_send_ack(cmd);
      break;
    }

    case PROTO_CMD_SET_ACCEL_LUT_CHUNK: {
      if (len < 5) {
        proto_send_nack(cmd, PROTO_NACK_BAD_LEN);
        break;
      }
      uint8_t axis = payload[0];
      uint16_t offset = (uint16_t)(payload[1] | (payload[2] << 8));
      uint16_t count = (uint16_t)(payload[3] | (payload[4] << 8));
      if (axis > 1 || (uint32_t)len != 5u + (uint32_t)count * 2u ||
          (uint32_t)offset + count > PROTO_ACCEL_LUT_SIZE) {
        proto_send_nack(cmd, PROTO_NACK_BAD_LEN);
        break;
      }
      int16_t *lut = (axis == 0) ? g_accel_lut_x : g_accel_lut_y;
      for (uint16_t i = 0; i < count; i++) {
        const uint8_t *p = &payload[5 + i * 2];
        lut[offset + i] = (int16_t)(p[0] | (p[1] << 8));
      }
      proto_send_ack(cmd);
      break;
    }

    case PROTO_CMD_SET_ANGLE: {
      if (len != 5) {
        proto_send_nack(cmd, PROTO_NACK_BAD_LEN);
        break;
      }
      g_angle_enabled = payload[0] != 0;
      float angle_deg;
      memcpy(&angle_deg, &payload[1], sizeof(float));
      float rad = angle_deg * (PROTO_PI / 180.0f);
      g_angle_cos = cosf(rad);
      g_angle_sin = sinf(rad);
      proto_send_ack(cmd);
      break;
    }

    case PROTO_CMD_SET_SNAP: {
      if (len != 5) {
        proto_send_nack(cmd, PROTO_NACK_BAD_LEN);
        break;
      }
      g_snap_enabled = payload[0] != 0;
      float threshold;
      memcpy(&threshold, &payload[1], sizeof(float));
      g_snap_threshold = threshold;
      proto_send_ack(cmd);
      break;
    }

    case PROTO_CMD_SET_ACTIVE: {
      if (len != 1) {
        proto_send_nack(cmd, PROTO_NACK_BAD_LEN);
        break;
      }
      g_active = payload[0] != 0;
      proto_send_ack(cmd);
      break;
    }

    default:
      proto_send_nack(cmd, PROTO_NACK_UNKNOWN_CMD);
      break;
  }
}

static void proto_feed_byte(uint8_t b) {
  switch (g_ps) {
    case PS_SYNC:
      if (b == PROTO_SYNC) g_ps = PS_CMD;
      break;

    case PS_CMD:
      g_frame_cmd = b;
      g_checksum_acc = b;
      g_ps = PS_LEN_LO;
      break;

    case PS_LEN_LO:
      g_frame_len = b;
      g_checksum_acc += b;
      g_ps = PS_LEN_HI;
      break;

    case PS_LEN_HI:
      g_frame_len |= ((uint16_t)b) << 8;
      g_checksum_acc += b;
      if (g_frame_len > PROTO_MAX_PAYLOAD) {
        // Can't buffer it; resync rather than overflow.
        g_ps = PS_SYNC;
        break;
      }
      g_frame_idx = 0;
      g_ps = (g_frame_len == 0) ? PS_CHECKSUM : PS_PAYLOAD;
      break;

    case PS_PAYLOAD:
      g_frame_payload[g_frame_idx++] = b;
      g_checksum_acc += b;
      if (g_frame_idx >= g_frame_len) g_ps = PS_CHECKSUM;
      break;

    case PS_CHECKSUM: {
      uint8_t sum = (uint8_t)(g_checksum_acc + b);
      if (sum == 0) {
        proto_handle_frame(g_frame_cmd, g_frame_payload, g_frame_len);
      }
      // Bad checksum: silently drop and resync — no reliable frame to NACK against.
      g_ps = PS_SYNC;
      break;
    }
  }
}

static void cdc_task(void) {
  uint8_t buf[64];
  while (tud_cdc_available()) {
    uint32_t n = tud_cdc_read(buf, sizeof(buf));
    for (uint32_t i = 0; i < n; i++) proto_feed_byte(buf[i]);
  }
}

//--------------------------------------------------------------------+
// Generic HID mouse report layout — parsed from each mouse's own report
// descriptor at mount time, rather than assuming the fixed 3-byte boot
// format. Covers the vast majority of real mice: buttons on the Button
// usage page, X/Y/Wheel on the Generic Desktop page, and horizontal
// scroll (AC Pan) on the Consumer page — with or without a Report ID
// prefix byte, and regardless of field bit width (8-bit boot-style or
// 16-bit report-protocol-style).
//--------------------------------------------------------------------+

typedef struct {
  bool present;
  uint8_t report_id;  // 0 = descriptor doesn't use Report IDs at all
  uint16_t bit_offset; // bit offset within the report payload (after the
                       // Report ID byte, if the descriptor uses one)
  uint8_t bit_size;
  bool is_signed;
} hid_field_t;

typedef struct {
  bool has_report_id;
  hid_field_t buttons; // bit_size = number of button bits (capped at 8)
  hid_field_t x, y, wheel, pan;
} mouse_layout_t;

// core1-only: written at mount, read per-report — both happen on core1
// (tuh_task() and its callbacks all run from core1_main()), so no lock needed.
static mouse_layout_t g_layout;

static uint32_t hid_read_unsigned(const uint8_t *data, uint8_t size) {
  switch (size) {
    case 1: return data[0];
    case 2: return (uint32_t)data[0] | ((uint32_t)data[1] << 8);
    case 4: return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
                   ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
    default: return 0;
  }
}

static int32_t hid_read_signed(const uint8_t *data, uint8_t size) {
  uint32_t raw = hid_read_unsigned(data, size);
  switch (size) {
    case 1: return (int32_t)(int8_t)raw;
    case 2: return (int32_t)(int16_t)raw;
    case 4: return (int32_t)raw;
    default: return 0;
  }
}

#define HID_LAYOUT_MAX_REPORT_IDS 8
#define HID_LAYOUT_GLOBAL_STACK_DEPTH 4
#define HID_LAYOUT_MAX_USAGE_STACK 16

typedef struct {
  uint16_t usage_page;
  int32_t logical_min;
  uint16_t report_size;
  uint16_t report_count;
  uint8_t report_id;
} hid_global_state_t;

// Parses a HID report descriptor (HID 1.11 §6.2.2) far enough to locate
// buttons/X/Y/Wheel/Pan Input fields — Output/Feature items and Collection
// nesting are walked (to keep Local-item resets and Global Push/Pop correct)
// but otherwise ignored. Only Variable Input fields are recognized (covers
// every mouse seen in practice); Array-type fields are skipped.
static void parse_mouse_report_descriptor(const uint8_t *desc, uint16_t len, mouse_layout_t *out) {
  memset(out, 0, sizeof(*out));
  if (!desc || len == 0) return;

  hid_global_state_t g = {0};
  hid_global_state_t g_stack[HID_LAYOUT_GLOBAL_STACK_DEPTH];
  uint8_t g_stack_depth = 0;

  uint32_t usage_stack[HID_LAYOUT_MAX_USAGE_STACK];
  uint8_t usage_stack_count = 0;
  bool usage_range_set = false;
  uint32_t usage_min = 0, usage_max = 0;

  struct { uint8_t report_id; uint16_t bit_cursor; } cursors[HID_LAYOUT_MAX_REPORT_IDS];
  uint8_t cursor_count = 0;

  uint16_t pos = 0;
  while (pos < len) {
    uint8_t item = desc[pos++];
    if (item == 0xFE) { // long item (rare) — skip entirely
      if (pos + 1 > len) break;
      uint8_t data_len = desc[pos];
      pos = (uint16_t)(pos + 2 + data_len);
      continue;
    }

    uint8_t size_code = item & 0x03;
    uint8_t size = (size_code == 3) ? 4 : size_code;
    uint8_t type = (item >> 2) & 0x03;
    uint8_t tag = (item >> 4) & 0x0F;
    if ((uint32_t)pos + size > len) break;
    const uint8_t *data = &desc[pos];
    pos = (uint16_t)(pos + size);

    if (type == RI_TYPE_GLOBAL) {
      switch (tag) {
        case RI_GLOBAL_USAGE_PAGE:  g.usage_page = (uint16_t)hid_read_unsigned(data, size); break;
        case RI_GLOBAL_LOGICAL_MIN: g.logical_min = hid_read_signed(data, size); break;
        case RI_GLOBAL_REPORT_SIZE: g.report_size = (uint16_t)hid_read_unsigned(data, size); break;
        case RI_GLOBAL_REPORT_COUNT: g.report_count = (uint16_t)hid_read_unsigned(data, size); break;
        case RI_GLOBAL_REPORT_ID:
          g.report_id = (uint8_t)hid_read_unsigned(data, size);
          out->has_report_id = true;
          break;
        case RI_GLOBAL_PUSH:
          if (g_stack_depth < HID_LAYOUT_GLOBAL_STACK_DEPTH) g_stack[g_stack_depth++] = g;
          break;
        case RI_GLOBAL_POP:
          if (g_stack_depth > 0) g = g_stack[--g_stack_depth];
          break;
        default: break;
      }
    } else if (type == RI_TYPE_LOCAL) {
      uint32_t u = hid_read_unsigned(data, size);
      uint32_t packed = (size == 4) ? u : (((uint32_t)g.usage_page << 16) | u);
      switch (tag) {
        case RI_LOCAL_USAGE:
          if (usage_stack_count < HID_LAYOUT_MAX_USAGE_STACK) usage_stack[usage_stack_count++] = packed;
          break;
        case RI_LOCAL_USAGE_MIN: usage_min = packed; usage_range_set = true; break;
        case RI_LOCAL_USAGE_MAX: usage_max = packed; usage_range_set = true; break;
        default: break;
      }
    } else if (type == RI_TYPE_MAIN) {
      uint32_t flags = (size > 0) ? hid_read_unsigned(data, size) : 0;

      if (tag == RI_MAIN_INPUT) {
        uint8_t report_id = g.report_id;
        uint8_t cidx = 0;
        for (; cidx < cursor_count; cidx++) {
          if (cursors[cidx].report_id == report_id) break;
        }
        if (cidx == cursor_count && cursor_count < HID_LAYOUT_MAX_REPORT_IDS) {
          cursors[cidx].report_id = report_id;
          cursors[cidx].bit_cursor = 0;
          cursor_count++;
        }
        uint16_t field_start_bit = cursors[cidx].bit_cursor;

        bool is_constant = (flags & 0x01) != 0; // Constant vs Data
        bool is_array = (flags & 0x02) == 0;    // Array vs Variable
        bool is_signed = g.logical_min < 0;

        if (!is_constant && !is_array && g.report_count > 0 && g.report_size > 0) {
          uint32_t field_usage_page = usage_range_set ? (usage_min >> 16) :
                                       (usage_stack_count > 0 ? (usage_stack[0] >> 16) : g.usage_page);

          if (field_usage_page == HID_USAGE_PAGE_BUTTON && !out->buttons.present) {
            // Buttons are packed LSB-first in usage order (bit0 = button 1),
            // matching the boot-mouse convention downstream already expects —
            // no need to resolve individual button usages, just the run of bits.
            out->buttons.present = true;
            out->buttons.report_id = report_id;
            out->buttons.bit_offset = field_start_bit;
            out->buttons.bit_size = (uint8_t)(g.report_count > 8 ? 8 : g.report_count);
            out->buttons.is_signed = false;
          } else {
            for (uint16_t i = 0; i < g.report_count; i++) {
              uint32_t usage;
              if (usage_range_set) {
                uint32_t range_page = usage_min >> 16;
                uint32_t lo = usage_min & 0xFFFF, hi = usage_max & 0xFFFF;
                uint32_t id = lo + i;
                if (id > hi) id = hi;
                usage = (range_page << 16) | id;
              } else if (usage_stack_count > 0) {
                usage = usage_stack[i < usage_stack_count ? i : (uint16_t)(usage_stack_count - 1)];
              } else {
                usage = 0;
              }

              uint16_t page = (uint16_t)(usage >> 16);
              uint16_t uid = (uint16_t)(usage & 0xFFFF);
              hid_field_t *target = NULL;
              if (page == HID_USAGE_PAGE_DESKTOP && uid == HID_USAGE_DESKTOP_X) target = &out->x;
              else if (page == HID_USAGE_PAGE_DESKTOP && uid == HID_USAGE_DESKTOP_Y) target = &out->y;
              else if (page == HID_USAGE_PAGE_DESKTOP && uid == HID_USAGE_DESKTOP_WHEEL) target = &out->wheel;
              else if (page == HID_USAGE_PAGE_CONSUMER && uid == HID_USAGE_CONSUMER_AC_PAN) target = &out->pan;

              if (target && !target->present && g.report_size <= 32) {
                target->present = true;
                target->report_id = report_id;
                target->bit_offset = (uint16_t)(field_start_bit + i * g.report_size);
                target->bit_size = (uint8_t)g.report_size;
                target->is_signed = is_signed;
              }
            }
          }
        }

        cursors[cidx].bit_cursor = (uint16_t)(field_start_bit + g.report_count * g.report_size);
      }

      // Local state resets after every Main item (Input/Output/Feature/
      // Collection/End Collection alike) — HID 1.11 §6.2.2.8.
      usage_stack_count = 0;
      usage_range_set = false;
    }
  }

  // Safety net: if the descriptor didn't yield usable X/Y (parse failure,
  // oversized/truncated descriptor, or a genuinely exotic layout), fall back
  // to the classic 3/5-byte boot-mouse layout rather than going silent —
  // matches this firmware's previously-shipped, confirmed-working behavior.
  if (!out->x.present || !out->y.present) {
    memset(out, 0, sizeof(*out));
    out->has_report_id = false;
    out->buttons = (hid_field_t){.present = true, .report_id = 0, .bit_offset = 0,  .bit_size = 8, .is_signed = false};
    out->x       = (hid_field_t){.present = true, .report_id = 0, .bit_offset = 8,  .bit_size = 8, .is_signed = true};
    out->y       = (hid_field_t){.present = true, .report_id = 0, .bit_offset = 16, .bit_size = 8, .is_signed = true};
    out->wheel   = (hid_field_t){.present = true, .report_id = 0, .bit_offset = 24, .bit_size = 8, .is_signed = true};
    out->pan     = (hid_field_t){.present = true, .report_id = 0, .bit_offset = 32, .bit_size = 8, .is_signed = true};
  }
}

static bool hid_field_in_report(const hid_field_t *f, uint8_t this_report_id) {
  return f->present && f->report_id == this_report_id;
}

// Reads bit_size bits starting at bit_offset from payload (LSB-first, per
// HID bit packing), sign-extending if is_signed. Returns 0 if the field
// would read past payload_len — e.g. a mouse whose boot-style report omits
// wheel/pan bytes entirely for plain movement reports.
static int32_t hid_extract_field(const uint8_t *payload, uint16_t payload_len, const hid_field_t *f) {
  if (f->bit_size == 0 || f->bit_size > 32) return 0;
  uint32_t bit_end = (uint32_t)f->bit_offset + f->bit_size;
  if ((bit_end + 7) / 8 > payload_len) return 0;

  uint32_t raw = 0;
  for (uint8_t i = 0; i < f->bit_size; i++) {
    uint32_t bit_idx = f->bit_offset + i;
    uint8_t bit = (payload[bit_idx / 8] >> (bit_idx % 8)) & 1;
    raw |= ((uint32_t)bit) << i;
  }
  if (f->is_signed && f->bit_size < 32 && (raw & (1u << (f->bit_size - 1)))) {
    raw |= ~((1u << f->bit_size) - 1);
  }
  return (int32_t)raw;
}

static void dbg_log_layout(const mouse_layout_t *l) {
  dbg_printf("[layout] report_id=%d btn(id=%d off=%u n=%u) x(id=%d off=%u sz=%u) y(id=%d off=%u sz=%u) "
             "wheel(id=%d off=%u sz=%u present=%d) pan(id=%d off=%u sz=%u present=%d)\r\n",
             l->has_report_id, l->buttons.report_id, l->buttons.bit_offset, l->buttons.bit_size,
             l->x.report_id, l->x.bit_offset, l->x.bit_size, l->y.report_id, l->y.bit_offset, l->y.bit_size,
             l->wheel.report_id, l->wheel.bit_offset, l->wheel.bit_size, l->wheel.present,
             l->pan.report_id, l->pan.bit_offset, l->pan.bit_size, l->pan.present);
}

//--------------------------------------------------------------------+
// Core 1: USB host (PIO-USB), reads the physical mouse
//--------------------------------------------------------------------+

static void core1_main(void) {
  sleep_ms(10);

  // Request Report Protocol, not Boot Protocol — boot-capable mice often
  // truncate their boot-protocol report to buttons/x/y only, dropping wheel
  // data entirely. Report Protocol gets the mouse's real report layout,
  // which parse_mouse_report_descriptor() below knows how to read.
  tuh_hid_set_default_protocol(HID_PROTOCOL_REPORT);

  pio_usb_configuration_t pio_cfg = PIO_USB_DEFAULT_CONFIG;
  tuh_configure(1, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &pio_cfg);
  tuh_init(1);

  while (true) {
    tuh_task();
  }
}

void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *desc_report, uint16_t desc_len) {
  uint8_t const itf_protocol = tuh_hid_interface_protocol(dev_addr, instance);

  if (itf_protocol == HID_ITF_PROTOCOL_MOUSE) {
    g_mouse_dev_addr = dev_addr;
    g_mouse_instance = instance;
    g_link_state = LINK_MOUNTED_MOUSE;
    parse_mouse_report_descriptor(desc_report, desc_len, &g_layout);
  } else if (g_link_state != LINK_MOUNTED_MOUSE) {
    g_link_state = LINK_MOUNTED_OTHER;
  }

  uint16_t vid = 0, pid = 0;
  tuh_vid_pid_get(dev_addr, &vid, &pid);
  dbg_printf("\r\n[mount] addr=%u inst=%u vid=%04x pid=%04x protocol=%u desc_len=%u\r\n",
             dev_addr, instance, vid, pid, itf_protocol, desc_len);
  if (desc_report && desc_len > 0) {
    dbg_hex_dump(desc_report, desc_len);
  }
  if (itf_protocol == HID_ITF_PROTOCOL_MOUSE) {
    dbg_log_layout(&g_layout);
  }

  // Request reports regardless of protocol for now, so non-boot-protocol
  // mice (common on gaming mice) still show up in the debug log below.
  tuh_hid_receive_report(dev_addr, instance);
}

void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance) {
  dbg_printf("[umount] addr=%u inst=%u\r\n", dev_addr, instance);
  if (dev_addr == g_mouse_dev_addr && instance == g_mouse_instance) {
    g_mouse_dev_addr = 0xFF;
    g_mouse_instance = 0xFF;
    g_link_state = LINK_NONE;
  }
}

// speed in mm/s = counts/ms * 25400 / DPI — matches themouseapp.cpp:686-687.
static float accel_speed_mm_s(int8_t counts, float dt_ms) {
  if (dt_ms <= 0.0f || g_mouse_dpi == 0) return 0.0f;
  return fabsf((float)counts) * 25400.0f / (dt_ms * (float)g_mouse_dpi);
}

static int16_t accel_lut_at(const int16_t *lut, float speed) {
  int idx = (int)(speed / g_accel_max_speed * PROTO_ACCEL_LUT_SIZE);
  if (idx < 0) idx = 0;
  if (idx >= PROTO_ACCEL_LUT_SIZE) idx = PROTO_ACCEL_LUT_SIZE - 1;
  return lut[idx];
}

// core1-only — timestamps successive reports from the physical mouse to
// derive dt_ms for the accel curve lookup.
static uint64_t g_last_report_us = 0;

// core1-only state for angle correction (rotation remainder) and snap pass
// 1 (EMA direction + its own remainder) — see themouseapp.cpp steps 0 and
// 0.5. Both operate on the raw integer delta, before accel/sens scaling.
static float g_rot_carry_x = 0.0f, g_rot_carry_y = 0.0f;
static float g_ema_x = 0.0f, g_ema_y = 0.0f;
static float g_snap1_carry_x = 0.0f, g_snap1_carry_y = 0.0f;

static int8_t clamp_i8(int v) {
  if (v > 127) return 127;
  if (v < -127) return -127;
  return (int8_t)v;
}

// Latched across reports whose report_id doesn't carry button data (e.g. a
// wheel-only report on a mouse that splits fields across report IDs) —
// button state is a level, not a delta, so it must not reset just because
// this particular report didn't mention it.
static uint8_t g_latched_buttons = 0;

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *report, uint16_t len) {
  // Stop logging every raw report here (core1) to avoid contending with
  // core0's own CDC debug writes in hid_task().
  if (tuh_hid_interface_protocol(dev_addr, instance) == HID_ITF_PROTOCOL_MOUSE && len > 0) {
    uint8_t this_report_id = g_layout.has_report_id ? report[0] : 0;
    const uint8_t *payload = g_layout.has_report_id ? report + 1 : report;
    uint16_t payload_len = g_layout.has_report_id ? (uint16_t)(len - 1) : len;

    if (hid_field_in_report(&g_layout.buttons, this_report_id)) {
      g_latched_buttons = (uint8_t)hid_extract_field(payload, payload_len, &g_layout.buttons);
    }

    // Only reports that carry both X and Y drive the transform pipeline and
    // the accel-timing clock below — a wheel-only report on a split-report
    // mouse must not perturb angle/snap carry state or accel dt_ms.
    bool has_xy = hid_field_in_report(&g_layout.x, this_report_id) &&
                  hid_field_in_report(&g_layout.y, this_report_id);
    int rx = 0, ry = 0;
    int16_t accel_x_q8 = 256, accel_y_q8 = 256;
    bool have_accel = false;

    if (has_xy) {
      int raw_x = clamp_i8((int)hid_extract_field(payload, payload_len, &g_layout.x));
      int raw_y = clamp_i8((int)hid_extract_field(payload, payload_len, &g_layout.y));
      rx = raw_x;
      ry = raw_y;

      // g_active gates the entire transform pipeline — inactive (Dashboard
      // Stop, or nothing has told the device to start yet) means pure bare
      // passthrough, matching driver-mode's "off" behavior.
      if (g_active) {
        // Step 0: angle correction (rotate raw delta), matches themouseapp.cpp:559-575.
        if (g_angle_enabled) {
          float fx = (float)raw_x * g_angle_cos - (float)raw_y * g_angle_sin + g_rot_carry_x;
          float fy = (float)raw_x * g_angle_sin + (float)raw_y * g_angle_cos + g_rot_carry_y;
          rx = (int)roundf(fx);
          ry = (int)roundf(fy);
          g_rot_carry_x = fx - rx;
          g_rot_carry_y = fy - ry;
          rx = clamp_i8(rx);
          ry = clamp_i8(ry);
        }

        // Step 0.5: angle snapping, pre-scale EMA-direction pass, matches
        // themouseapp.cpp:577-618 — hysteresis via EMA so a lone off-axis
        // count during an otherwise straight stroke doesn't defeat the snap.
        if (g_snap_enabled && g_snap_threshold > 0.0f && (rx != 0 || ry != 0)) {
          g_ema_x = 0.9f * g_ema_x + 0.1f * (float)rx;
          g_ema_y = 0.9f * g_ema_y + 0.1f * (float)ry;
          float ema_mag = sqrtf(g_ema_x * g_ema_x + g_ema_y * g_ema_y);
          bool near_h = false, near_v = false;
          if (ema_mag > 0.01f) {
            float angle_deg = atan2f(g_ema_y, g_ema_x) * (180.0f / PROTO_PI);
            if (angle_deg < 0) angle_deg += 360.0f;
            near_h = angle_deg < g_snap_threshold || angle_deg > 360.0f - g_snap_threshold ||
                     (angle_deg > 180.0f - g_snap_threshold && angle_deg < 180.0f + g_snap_threshold);
            near_v = (angle_deg > 90.0f - g_snap_threshold && angle_deg < 90.0f + g_snap_threshold) ||
                     (angle_deg > 270.0f - g_snap_threshold && angle_deg < 270.0f + g_snap_threshold);
          }
          if (near_h) {
            float nx = (float)rx + g_snap1_carry_x;
            rx = (int)roundf(nx);
            g_snap1_carry_x = nx - rx;
            ry = 0;
            g_snap1_carry_y = 0.0f;
          } else if (near_v) {
            float ny = (float)ry + g_snap1_carry_y;
            ry = (int)roundf(ny);
            g_snap1_carry_y = ny - ry;
            rx = 0;
            g_snap1_carry_x = 0.0f;
          } else {
            g_snap1_carry_x = 0.0f;
            g_snap1_carry_y = 0.0f;
          }
        }
        rx = clamp_i8(rx);
        ry = clamp_i8(ry);
      } else {
        // Zero the rotation/snap-pass-1 carries so a later Start doesn't
        // resume with stale fractional state from before Stop was pressed.
        g_rot_carry_x = 0.0f; g_rot_carry_y = 0.0f;
        g_ema_x = 0.0f; g_ema_y = 0.0f;
        g_snap1_carry_x = 0.0f; g_snap1_carry_y = 0.0f;
      }

      uint64_t now_us = time_us_64();
      float dt_ms = (g_last_report_us == 0) ? 0.0f : (float)(now_us - g_last_report_us) / 1000.0f;
      g_last_report_us = now_us;

      // Step 2: accel curve lookup, using the rotated+snapped delta (rx/ry),
      // matches themouseapp.cpp:685-711 (speed computed from post-transform ms.x/y).
      if (g_active && g_accel_enabled) {
        float speed_x = accel_speed_mm_s((int8_t)rx, dt_ms);
        float speed_y = accel_speed_mm_s((int8_t)ry, dt_ms);
        if (g_accel_multi) {
          accel_x_q8 = accel_lut_at(g_accel_lut_x, speed_x);
          accel_y_q8 = accel_lut_at(g_accel_lut_y, speed_y);
        } else {
          float shared_speed = sqrtf(speed_x * speed_x + speed_y * speed_y);
          int16_t v = accel_lut_at(g_accel_lut_x, shared_speed);
          accel_x_q8 = v;
          accel_y_q8 = v;
        }
      }
      have_accel = true;
    }

    int wheel_delta = hid_field_in_report(&g_layout.wheel, this_report_id)
                           ? clamp_i8((int)hid_extract_field(payload, payload_len, &g_layout.wheel))
                           : 0;
    int pan_delta = hid_field_in_report(&g_layout.pan, this_report_id)
                        ? clamp_i8((int)hid_extract_field(payload, payload_len, &g_layout.pan))
                        : 0;

    critical_section_enter_blocking(&g_mouse_lock);
    g_mouse.buttons = g_latched_buttons;
    if (has_xy) {
      g_mouse.x = clamp_i8((int)g_mouse.x + rx);
      g_mouse.y = clamp_i8((int)g_mouse.y + ry);
    }
    if (have_accel) {
      g_mouse.accel_x_q8 = accel_x_q8;
      g_mouse.accel_y_q8 = accel_y_q8;
    }
    g_mouse.wheel = clamp_i8((int)g_mouse.wheel + wheel_delta);
    g_mouse.pan = clamp_i8((int)g_mouse.pan + pan_delta);
    g_mouse.pending = true;
    critical_section_exit(&g_mouse_lock);
  }

  tuh_hid_receive_report(dev_addr, instance);
}

//--------------------------------------------------------------------+
// Core 0: USB device (native), presents as a HID mouse to the PC
//--------------------------------------------------------------------+

// Q8.8 fixed-point remainder carried between ticks so a ratio < 1.0x
// doesn't just truncate every small delta to zero — mirrors carryX/carryY
// in themouseapp.cpp's own scaling step.
static int32_t g_carry_x_q8 = 0;
static int32_t g_carry_y_q8 = 0;

// Q8.8 scaled delta including carry, not yet rounded/clamped to int8 — split
// out from the old single-shot apply_ratio() so snap pass 2 can inspect the
// scaled (dx,dy) pair jointly before finalizing, matching themouseapp.cpp's
// "4. Transform mouse stroke" / "4.5 Angle Snapping" ordering.
static int32_t scale_axis(int8_t delta, int16_t ratio_q8, int32_t carry_q8) {
  return (int32_t)delta * ratio_q8 + carry_q8;
}

static int8_t finalize_axis(int32_t scaled_q8, int32_t *carry_q8) {
  int32_t out = scaled_q8 >> 8; // floor division (two's complement), matches themouseapp.cpp's floor(dx)
  *carry_q8 = scaled_q8 - (out << 8);
  if (out > 127) out = 127;
  else if (out < -127) out = -127;
  return (int8_t)out;
}

static void hid_task(void) {
  static uint32_t last_status_ms = 0;
  bool ready = tud_hid_ready();

  uint32_t now = to_ms_since_boot(get_absolute_time());
  if (now - last_status_ms >= 1000) {
    last_status_ms = now;
    dbg_printf("[hid_task] mounted=%d ready=%d\r\n", tud_mounted(), ready);
  }

  if (!ready) return;

  mouse_state_t local;
  critical_section_enter_blocking(&g_mouse_lock);
  local = g_mouse;
  // x/y/wheel/pan are deltas accumulated since the last tick (see
  // mouse_state_t) — zero them now that they've been consumed, so a mouse
  // that reports wheel on a different report_id than x/y doesn't have its
  // last nonzero wheel delta resent on every subsequent movement-only report.
  // buttons/accel_*_q8 are latched state and intentionally left alone.
  g_mouse.x = 0;
  g_mouse.y = 0;
  g_mouse.wheel = 0;
  g_mouse.pan = 0;
  g_mouse.pending = false;
  critical_section_exit(&g_mouse_lock);

  if (!local.pending) return;

  int8_t out_x, out_y;
  if (!g_active) {
    // Inactive: pure passthrough. Zero the carries so a later Start doesn't
    // resume with stale fractional state from before Stop was pressed.
    out_x = local.x;
    out_y = local.y;
    g_carry_x_q8 = 0;
    g_carry_y_q8 = 0;
  } else {
    // Combine sensitivity ratio and accel curve multiplier (both Q8.8) before
    // the final scale — mirrors live_x/live_y = accel_mult * X_RATIO in
    // themouseapp.cpp (Randomizer's base_mult is always 1.0 here, out of scope).
    int32_t combined_x_q8 = ((int32_t)g_x_ratio_q8 * local.accel_x_q8) >> 8;
    int32_t combined_y_q8 = ((int32_t)g_y_ratio_q8 * local.accel_y_q8) >> 8;

    int32_t scaled_x_q8 = scale_axis(local.x, (int16_t)combined_x_q8, g_carry_x_q8);
    int32_t scaled_y_q8 = scale_axis(local.y, (int16_t)combined_y_q8, g_carry_y_q8);

    // Step 4.5: angle snapping, post-scale magnitude-preserving pass, matches
    // themouseapp.cpp:721-758 — redirects the full scaled vector onto the
    // nearest axis rather than just dropping the off-axis component, to
    // avoid float-rounding lateral drift.
    if (g_snap_enabled && g_snap_threshold > 0.0f && (scaled_x_q8 != 0 || scaled_y_q8 != 0)) {
      float fx = scaled_x_q8 / 256.0f;
      float fy = scaled_y_q8 / 256.0f;
      float angle_deg = atan2f(fy, fx) * (180.0f / PROTO_PI);
      if (angle_deg < 0) angle_deg += 360.0f;

      float snapped = angle_deg;
      bool should_snap = false;
      if (fabsf(angle_deg - 0.0f) < g_snap_threshold || fabsf(angle_deg - 360.0f) < g_snap_threshold) {
        snapped = 0.0f; should_snap = true;
      } else if (fabsf(angle_deg - 90.0f) < g_snap_threshold) {
        snapped = 90.0f; should_snap = true;
      } else if (fabsf(angle_deg - 180.0f) < g_snap_threshold) {
        snapped = 180.0f; should_snap = true;
      } else if (fabsf(angle_deg - 270.0f) < g_snap_threshold) {
        snapped = 270.0f; should_snap = true;
      }

      if (should_snap) {
        float mag = sqrtf(fx * fx + fy * fy);
        if (snapped == 0.0f)        { fx = mag;  fy = 0.0f; }
        else if (snapped == 180.0f) { fx = -mag; fy = 0.0f; }
        else if (snapped == 90.0f)  { fx = 0.0f; fy = mag;  }
        else                        { fx = 0.0f; fy = -mag; }
        scaled_x_q8 = (int32_t)(fx * 256.0f);
        scaled_y_q8 = (int32_t)(fy * 256.0f);
      }
    }

    out_x = finalize_axis(scaled_x_q8, &g_carry_x_q8);
    out_y = finalize_axis(scaled_y_q8, &g_carry_y_q8);
  }

  bool sent = tud_hid_mouse_report(0, local.buttons, out_x, out_y, local.wheel, local.pan);
  dbg_printf("[send] btn=%u x=%d y=%d wheel=%d sent=%d\r\n", local.buttons, out_x, out_y, local.wheel, sent);
}

static void led_task(void) {
  static uint32_t last_toggle_ms = 0;
  static bool led_on = false;

  switch (g_link_state) {
    case LINK_NONE:
      led_on = false;
      break;
    case LINK_MOUNTED_MOUSE:
      led_on = true;
      break;
    case LINK_MOUNTED_OTHER: {
      uint32_t now = to_ms_since_boot(get_absolute_time());
      if (now - last_toggle_ms >= 250) {
        last_toggle_ms = now;
        led_on = !led_on;
      }
      break;
    }
  }

  gpio_put(PICO_DEFAULT_LED_PIN, led_on);
}

int main(void) {
  // 125MHz default isn't a clean multiple of 12MHz (USB reference clock);
  // PIO-USB needs the sysclock to divide evenly.
  set_sys_clock_khz(120000, true);

  critical_section_init(&g_mouse_lock);

  // Neutral (1.0x) until real curve data lands, so a SET_ACCEL_CONFIG that
  // enables accel arriving before its LUT chunks doesn't freeze the cursor
  // on that axis (BSS-zeroed Q8.8 would otherwise read as a 0x multiplier).
  for (int i = 0; i < PROTO_ACCEL_LUT_SIZE; i++) {
    g_accel_lut_x[i] = 256;
    g_accel_lut_y[i] = 256;
  }

  gpio_init(PICO_DEFAULT_LED_PIN);
  gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);

  sleep_ms(10);

  multicore_reset_core1();
  multicore_launch_core1(core1_main);

  tud_init(0);

  while (true) {
    tud_task();
    cdc_task();
    hid_task();
    led_task();
  }
}

//--------------------------------------------------------------------+
// Required TinyUSB device HID callbacks (unused for a boot mouse)
//--------------------------------------------------------------------+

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
