#ifndef PROTOCOL_H_
#define PROTOCOL_H_

#include <stdint.h>

// Config-push protocol between the.mouse.app (Electron main process) and
// this firmware, carried over the existing CDC serial interface. Debug
// logging (dbg_printf() in main.c) also rides this same stream, framed as
// PROTO_CMD_DEBUG_LOG rather than loose ASCII, so the PC side can always
// tell it apart from config-protocol frames by checksum rather than by
// "didn't parse as anything else." The frame parser still resyncs on any
// malformed frame rather than assume clean framing (e.g. mid-boot noise
// before the first valid SYNC byte).
//
// Wire format, all multi-byte fields little-endian:
//
//   [0]         SYNC        0xA5
//   [1]         CMD         one of PROTO_CMD_*
//   [2..3]      LEN         payload length (u16), 0..PROTO_MAX_PAYLOAD
//   [4..4+LEN)  PAYLOAD
//   [4+LEN]     CHECKSUM    u8, s.t. (CMD + LEN_LO + LEN_HI + sum(payload)
//                            + CHECKSUM) & 0xFF == 0. SYNC is not included.
//
// Fixed-point convention: sensitivity ratios and curve multipliers are
// Q8.8 (value * 256), signed 16-bit, matching the range/precision the C++
// app already computes in themouseapp.cpp — the PC does all the math and
// pushes finished values; firmware only ever multiplies and shifts.

#define PROTO_SYNC 0xA5
#define PROTO_MAX_PAYLOAD 240 // fits inside CFG_TUD_CDC_RX_BUFSIZE (256) with header/checksum room

// Matches ACCEL_LUT_SIZE in Source/themouseapp/themouseapp.cpp — keep in sync.
#define PROTO_ACCEL_LUT_SIZE 512

typedef enum {
  // Handshake
  PROTO_CMD_IDENTIFY_REQ  = 0x01, // PC -> device, empty payload
  PROTO_CMD_IDENTIFY_RESP = 0x02, // device -> PC, payload: PROTO_IDENTIFY_MAGIC (11) + fw_major,fw_minor,fw_patch (u8 each)

  // Static config (bare passthrough scope: Sensitivity, Accel Curve, Angle
  // Correction, Snap — see project memory project_rp2040_hardware_middleman
  // for why the Randomizer is explicitly excluded)
  PROTO_CMD_SET_XY_SENS      = 0x10, // PC -> device, payload: int16 x_ratio_q8_8, int16 y_ratio_q8_8

  // Accel curve: scalar config first, then the 512-entry LUT(s) in chunks
  // (a single frame can't hold 512 x int16 inside PROTO_MAX_PAYLOAD).
  // Mirrors themouseapp.cpp's ACCEL_LUT_SIZE/ACCEL_MAX_SPEED/ACCEL_MULTI —
  // direct bucket-index lookup, no interpolation.
  PROTO_CMD_SET_ACCEL_CONFIG    = 0x20, // PC -> device, payload: u8 enabled, u8 multi, float32 max_speed_mm_s LE, u16 dpi LE
  PROTO_CMD_SET_ACCEL_LUT_CHUNK = 0x21, // PC -> device, payload: u8 axis(0=X/shared,1=Y), u16 offset, u16 count, int16[count] q8_8 LE

  // Angle correction: pushes the raw angle, not precomputed cos/sin — the
  // device computes cosf/sinf once per config push (not per-report), same
  // idea as the accel LUT being computed PC-side rather than in firmware.
  PROTO_CMD_SET_ANGLE = 0x30, // PC -> device, payload: u8 enabled, float32 angle_degrees LE

  // Angle snapping: two-pass, matches themouseapp.cpp's pre-scale
  // (EMA-direction, hard-locks the raw rotated delta) and post-scale
  // (hard-locks the final scaled delta) passes.
  PROTO_CMD_SET_SNAP = 0x40, // PC -> device, payload: u8 enabled, float32 threshold_degrees LE

  // Start/Stop from the Dashboard: inactive = pure bare passthrough (every
  // transform below is skipped, raw deltas forwarded unmodified), active =
  // apply whatever's currently configured. Defaults to inactive at boot,
  // so a freshly-flashed or freshly-plugged-in device is transparent until
  // the.mouse.app explicitly turns it on.
  PROTO_CMD_SET_ACTIVE = 0x50, // PC -> device, payload: u8 active

  // Diagnostics: rides the same CDC stream as config frames rather than
  // being unframed loose ASCII, so the PC side can tell debug text apart
  // from binary frames deterministically (checksum-validated) instead of
  // by "didn't parse as anything else" heuristics.
  PROTO_CMD_DEBUG_LOG = 0x60, // device -> PC, payload: raw ASCII text (no NUL terminator, may contain \r\n)

  // Live telemetry, pushed unsolicited on a fixed cadence (see
  // TELEMETRY_INTERVAL_MS in main.c) — feeds the in-app live multiplier
  // display and accel-curve trail (the same UI driver mode's stdout
  // "live-sens" line already feeds) plus the polling-rate readouts, which
  // driver mode has no equivalent of. Payload, all little-endian:
  //   [0]      u8     active (0/1) — Dashboard Start/Stop state
  //   [1..2]   int16  live_x_q8   Q8.8, combined accel*sens multiplier, X (1.0 == 256 when inactive)
  //   [3..4]   int16  live_y_q8   Q8.8, same, Y
  //   [5..8]   float  speed_x_mm_s  LE, axial mouse speed, X (0 if no XY-carrying report yet)
  //   [9..12]  float  speed_y_mm_s  LE, same, Y
  //   [13..14] u16    mouse_poll_hz   LE, measured physical-mouse report rate (host side)
  //   [15..16] u16    device_poll_hz  LE, measured PC-facing report send rate (device side)
  PROTO_CMD_TELEMETRY = 0x61,

  // Experimental: pins a guaranteed-minimum HID report rate by having the
  // device emit synthetic zero-delta reports to fill any gap wider than
  // the configured interval, rather than only sending when the physical
  // mouse actually produced something new. Purely a link-cadence knob —
  // 1000Hz is the hard ceiling regardless of min_hz requested, since
  // RP2040's native USB is Full-Speed-only (bInterval already fixed at
  // 1ms/1000Hz in usb_descriptors.c; nothing sent faster than that would
  // ever actually get polled). See CLAUDE.md's "Input Method" section.
  PROTO_CMD_SET_PIN_RATE = 0x70, // PC -> device, payload: u8 enabled, u16 min_hz LE

  // Replies
  PROTO_CMD_ACK  = 0x7E, // device -> PC, payload: 1 byte = the CMD being acked
  PROTO_CMD_NACK = 0x7F, // device -> PC, payload: 2 bytes = CMD being nacked, reason code
} proto_cmd_t;

typedef enum {
  PROTO_NACK_BAD_LEN     = 0x01,
  PROTO_NACK_UNKNOWN_CMD = 0x02,
} proto_nack_reason_t;

#define PROTO_IDENTIFY_MAGIC "THEMOUSE-MM"
#define PROTO_IDENTIFY_MAGIC_LEN 11

#define PROTO_FW_VERSION_MAJOR 0
#define PROTO_FW_VERSION_MINOR 1
#define PROTO_FW_VERSION_PATCH 0

#endif /* PROTOCOL_H_ */
