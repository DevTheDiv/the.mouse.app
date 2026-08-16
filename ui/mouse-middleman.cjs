'use strict';
// Optional link to the RP2040 hardware middleman prototype
// (firmware/rp2040-middleman/) — a no-kernel-driver alternative input path.
// Entirely optional: if the device isn't plugged in, `serialport` isn't
// installed/loadable, or the handshake never completes, this module is a
// no-op and the existing Interception-driven pipeline is unaffected.
//
// Wire protocol mirrors firmware/rp2040-middleman/src/protocol.h — keep
// the two in sync if either changes.

const SYNC = 0xa5;
const CMD = {
  IDENTIFY_REQ: 0x01,
  IDENTIFY_RESP: 0x02,
  SET_XY_SENS: 0x10,
  SET_ACCEL_CONFIG: 0x20,
  SET_ACCEL_LUT_CHUNK: 0x21,
  SET_ANGLE: 0x30,
  SET_SNAP: 0x40,
  SET_ACTIVE: 0x50,
  DEBUG_LOG: 0x60,
  TELEMETRY: 0x61,
  SET_PIN_RATE: 0x70,
  ACK: 0x7e,
  NACK: 0x7f,
};
const IDENTIFY_MAGIC = 'THEMOUSE-MM';
const MAX_PAYLOAD = 240;
const ACCEL_LUT_SIZE = 512; // matches PROTO_ACCEL_LUT_SIZE / ACCEL_LUT_SIZE in themouseapp.cpp
const ACCEL_LUT_CHUNK_ENTRIES = 100; // 5-byte header + 100*2 = 205 bytes, well under MAX_PAYLOAD

// The firmware no longer has a fixed VID/PID to filter on: it clones the
// physical mouse's own device identity (see firmware's usb_descriptors.c /
// notes/usb-identity-passthrough.md) and — as of the deferred-connect
// change in main() — doesn't even present itself to the PC at all until a
// mouse has mounted on its host side, so in practice its VID/PID is
// whatever mouse is plugged into it (SteelSeries, Logitech, Razer,
// whatever), never TinyUSB's old 0xCafe/0x4004 placeholder. VID/PID can no
// longer serve as a candidate filter at all, so every serial port gets
// probed with the IDENTIFY handshake (magic string in the payload) — that
// was already the only authoritative check; this just removes the
// now-meaningless pre-filter in front of it.
const SCAN_INTERVAL_MS = 3000;
const IDENTIFY_TIMEOUT_MS = 1000;

let SerialPortCtor = null;
try {
  ({ SerialPort: SerialPortCtor } = require('serialport'));
} catch (e) {
  console.warn('[mouse-middleman] serialport not available, hardware middleman link disabled:', e.message);
}

let port = null;
let rxBuf = Buffer.alloc(0);
let identifyPending = null; // { resolve, timer }
let scanTimer = null;
let desiredRatios = { x: 1, y: 1 }; // last-known-good, pushed as soon as a device identifies
let desiredDpi = 800;
let desiredAccelCurve = null; // last-known-good { enabled, multiCurve, maxSpeed, lutX, lutY } or null
let desiredAngle = { enabled: false, degrees: 0 };
let desiredSnap = { enabled: false, thresholdDegrees: 0 };
let desiredActive = false; // Dashboard Start/Stop — device defaults inactive (pure passthrough) at boot
let desiredXyEnabled = false; // cached alongside desiredRatios, purely for telemetry's live-sens-shaped output below
let desiredPinRate = { enabled: false, hz: 1000 }; // experimental — see PROTO_CMD_SET_PIN_RATE in protocol.h
let telemetryCallback = null; // set via onTelemetry(); called with a live-sens-shaped object on each PROTO_CMD_TELEMETRY frame

function buildFrame(cmd, payload) {
  payload = payload || Buffer.alloc(0);
  const len = payload.length;
  const header = Buffer.from([SYNC, cmd, len & 0xff, (len >> 8) & 0xff]);
  let sum = cmd + (len & 0xff) + ((len >> 8) & 0xff);
  for (const b of payload) sum += b;
  const checksum = (0x100 - (sum & 0xff)) & 0xff;
  return Buffer.concat([header, payload, Buffer.from([checksum])]);
}

function encodeQ8_8(value) {
  let q = Math.round(value * 256);
  if (q > 32767) q = 32767;
  if (q < -32768) q = -32768;
  return q;
}

function isConnected() {
  return !!(port && port.isOpen && identifyPending === null && port.__identified);
}

function onFrame(cmd, payload) {
  if (cmd === CMD.IDENTIFY_RESP) {
    const magicOk = payload.length >= IDENTIFY_MAGIC.length &&
      payload.subarray(0, IDENTIFY_MAGIC.length).toString('ascii') === IDENTIFY_MAGIC;
    if (identifyPending) {
      clearTimeout(identifyPending.timer);
      const resolve = identifyPending.resolve;
      identifyPending = null;
      resolve(magicOk);
    }
    return;
  }
  if (cmd === CMD.NACK) {
    console.warn('[mouse-middleman] device NACKed cmd', payload[0], 'reason', payload[1]);
    return;
  }
  if (cmd === CMD.DEBUG_LOG) {
    console.log('[mouse-middleman:device]', payload.toString('ascii').replace(/[\r\n]+$/, ''));
    return;
  }
  if (cmd === CMD.TELEMETRY) {
    if (payload.length < 17 || !telemetryCallback) return;
    telemetryCallback({
      x: payload.readInt16LE(1) / 256,
      y: payload.readInt16LE(3) / 256,
      paused: false, // hardware mode has no equivalent of driver mode's P-key pause
      randomizerEnabled: false, // explicitly out of scope for hardware mode
      xyEnabled: desiredXyEnabled,
      accelEnabled: !!desiredAccelCurve?.enabled,
      angleEnabled: desiredAngle.enabled,
      snapEnabled: desiredSnap.enabled,
      speedX: payload.readFloatLE(5),
      speedY: payload.readFloatLE(9),
      mousePollHz: payload.readUInt16LE(13),
      devicePollHz: payload.readUInt16LE(15),
    });
    return;
  }
  // ACK: nothing to do yet — pushes are fire-and-forget.
}

function feedData(chunk) {
  rxBuf = Buffer.concat([rxBuf, chunk]);
  // The CDC stream also carries free-form ASCII debug text from the
  // firmware; scan for SYNC and drop anything that doesn't parse as a
  // well-formed, checksum-valid frame rather than assuming clean framing.
  for (;;) {
    const syncIdx = rxBuf.indexOf(SYNC);
    if (syncIdx === -1) {
      rxBuf = Buffer.alloc(0);
      return;
    }
    if (syncIdx > 0) rxBuf = rxBuf.subarray(syncIdx);
    if (rxBuf.length < 4) return;

    const cmd = rxBuf[1];
    const len = rxBuf[2] | (rxBuf[3] << 8);
    if (len > MAX_PAYLOAD) {
      rxBuf = rxBuf.subarray(1);
      continue;
    }
    const total = 4 + len + 1;
    if (rxBuf.length < total) return;

    const payload = rxBuf.subarray(4, 4 + len);
    const checksumByte = rxBuf[4 + len];
    let sum = cmd + (len & 0xff) + ((len >> 8) & 0xff);
    for (const b of payload) sum += b;
    sum = (sum + checksumByte) & 0xff;

    if (sum === 0) {
      onFrame(cmd, Buffer.from(payload));
      rxBuf = rxBuf.subarray(total);
    } else {
      rxBuf = rxBuf.subarray(1);
    }
  }
}

function sendIdentify(p) {
  return new Promise((resolve) => {
    identifyPending = {
      resolve,
      timer: setTimeout(() => {
        identifyPending = null;
        resolve(false);
      }, IDENTIFY_TIMEOUT_MS),
    };
    p.write(buildFrame(CMD.IDENTIFY_REQ));
  });
}

function pushXYSens(p, ratios) {
  const payload = Buffer.alloc(4);
  payload.writeInt16LE(encodeQ8_8(ratios.x), 0);
  payload.writeInt16LE(encodeQ8_8(ratios.y), 2);
  p.write(buildFrame(CMD.SET_XY_SENS, payload));
}

function pushAccelLutChunks(p, axis, lut) {
  for (let offset = 0; offset < ACCEL_LUT_SIZE; offset += ACCEL_LUT_CHUNK_ENTRIES) {
    const count = Math.min(ACCEL_LUT_CHUNK_ENTRIES, ACCEL_LUT_SIZE - offset);
    const payload = Buffer.alloc(5 + count * 2);
    payload.writeUInt8(axis, 0);
    payload.writeUInt16LE(offset, 1);
    payload.writeUInt16LE(count, 3);
    for (let i = 0; i < count; i++) {
      payload.writeInt16LE(encodeQ8_8(lut[offset + i] ?? 1), 5 + i * 2);
    }
    p.write(buildFrame(CMD.SET_ACCEL_LUT_CHUNK, payload));
  }
}

// curve: { enabled, multiCurve, maxSpeed, lutX, lutY } (same shape as the
// profile's accelCurve, see writeAccelLut() in electron.cjs) or null/undefined
// to just push a disabled config without touching any LUT data.
function sendAccelCurve(p, curve, dpi) {
  const enabled = !!curve?.enabled && Array.isArray(curve?.lutX) && curve.lutX.length > 0;
  const multi = !!curve?.multiCurve;

  const configPayload = Buffer.alloc(8);
  configPayload.writeUInt8(enabled ? 1 : 0, 0);
  configPayload.writeUInt8(multi ? 1 : 0, 1);
  configPayload.writeFloatLE(Number(curve?.maxSpeed) || 1500, 2);
  configPayload.writeUInt16LE(Math.max(0, Math.min(65535, Number(dpi) || 800)), 6);
  p.write(buildFrame(CMD.SET_ACCEL_CONFIG, configPayload));

  if (!enabled) return;
  pushAccelLutChunks(p, 0, curve.lutX);
  if (multi && Array.isArray(curve.lutY) && curve.lutY.length > 0) {
    pushAccelLutChunks(p, 1, curve.lutY);
  }
}

function pushAngle(p, angle) {
  const payload = Buffer.alloc(5);
  payload.writeUInt8(angle?.enabled ? 1 : 0, 0);
  payload.writeFloatLE(Number(angle?.degrees) || 0, 1);
  p.write(buildFrame(CMD.SET_ANGLE, payload));
}

function pushSnap(p, snap) {
  const payload = Buffer.alloc(5);
  payload.writeUInt8(snap?.enabled ? 1 : 0, 0);
  payload.writeFloatLE(Number(snap?.thresholdDegrees) || 0, 1);
  p.write(buildFrame(CMD.SET_SNAP, payload));
}

// Experimental — see PROTO_CMD_SET_PIN_RATE in protocol.h. 1000Hz is the
// real ceiling (RP2040's native USB is Full-Speed-only); clamped here too,
// not just firmware-side, so the UI can't push something misleading.
function pushPinRate(p, pinRate) {
  const payload = Buffer.alloc(3);
  payload.writeUInt8(pinRate?.enabled ? 1 : 0, 0);
  payload.writeUInt16LE(Math.max(0, Math.min(1000, Number(pinRate?.hz) || 0)), 1);
  p.write(buildFrame(CMD.SET_PIN_RATE, payload));
}

function pushActive(p, active) {
  p.write(buildFrame(CMD.SET_ACTIVE, Buffer.from([active ? 1 : 0])));
}

async function tryConnect(candidate) {
  return new Promise((resolve) => {
    const p = new SerialPortCtor({ path: candidate.path, baudRate: 115200 }, (err) => {
      if (err) {
        resolve(false);
        return;
      }
      p.on('data', feedData);
      p.on('close', () => {
        if (port === p) {
          port = null;
          console.log('[mouse-middleman] device disconnected');
        }
      });
      p.on('error', () => {});

      sendIdentify(p).then((ok) => {
        if (!ok) {
          p.close();
          resolve(false);
          return;
        }
        p.__identified = true;
        port = p;
        console.log('[mouse-middleman] identified device on', candidate.path);
        pushXYSens(p, desiredRatios);
        sendAccelCurve(p, desiredAccelCurve, desiredDpi);
        pushAngle(p, desiredAngle);
        pushSnap(p, desiredSnap);
        pushPinRate(p, desiredPinRate);
        pushActive(p, desiredActive);
        resolve(true);
      });
    });
  });
}

let scanning = false;

async function scanOnce() {
  if (!SerialPortCtor || port || scanning) return;
  scanning = true;
  try {
    let list;
    try {
      list = await SerialPortCtor.list();
    } catch {
      return;
    }
    // No VID/PID filter — see the comment above SCAN_INTERVAL_MS. Every
    // listed serial port gets a ~1s IDENTIFY probe (open, write, wait,
    // close on no/bad response) until one answers; the `scanning` guard
    // above keeps a slow full sweep (many COM ports) from overlapping with
    // itself on the next SCAN_INTERVAL_MS tick.
    for (const candidate of list) {
      if (await tryConnect(candidate)) return;
    }
  } finally {
    scanning = false;
  }
}

function start() {
  if (!SerialPortCtor || scanTimer) return;
  scanOnce();
  scanTimer = setInterval(scanOnce, SCAN_INTERVAL_MS);
}

function truthy10(value) {
  return value !== '0' && value !== 0 && value !== false;
}

// settings: the flat settings.ini-shaped object (XY_Enabled, X_Sensitivity,
// Y_Sensitivity, Mouse_DPI, Angle_Enabled, Angle_Value, Snap_Enabled,
// Snap_Threshold — see settings.ini fields in CLAUDE.md).
function pushSettings(settings) {
  const xyEnabled = truthy10(settings?.XY_Enabled);
  desiredXyEnabled = xyEnabled;
  const x = xyEnabled ? Number(settings?.X_Sensitivity ?? 1) : 1;
  const y = xyEnabled ? Number(settings?.Y_Sensitivity ?? 1) : 1;
  desiredRatios = { x: Number.isFinite(x) ? x : 1, y: Number.isFinite(y) ? y : 1 };

  const dpi = Number(settings?.Mouse_DPI ?? 800);
  desiredDpi = Number.isFinite(dpi) && dpi > 0 ? dpi : 800;

  // Angle_Enabled/Snap_Enabled default OFF (=== '1' check), unlike XY/Randomizer/Accel's default-ON — matches SettingsContext.jsx.
  desiredAngle = { enabled: settings?.Angle_Enabled === '1', degrees: Number(settings?.Angle_Value ?? 0) || 0 };
  desiredSnap = { enabled: settings?.Snap_Enabled === '1', thresholdDegrees: Number(settings?.Snap_Threshold ?? 0) || 0 };

  // Experimental, default OFF — see PROTO_CMD_SET_PIN_RATE in protocol.h.
  const pinHz = Number(settings?.Pin_Rate_Hz ?? 1000);
  desiredPinRate = { enabled: settings?.Pin_Rate_Enabled === '1', hz: Number.isFinite(pinHz) && pinHz > 0 ? pinHz : 1000 };

  if (isConnected()) {
    pushXYSens(port, desiredRatios);
    pushAngle(port, desiredAngle);
    pushSnap(port, desiredSnap);
    pushPinRate(port, desiredPinRate);
  }
}

// curve: the active profile's accelCurve object ({ enabled, multiCurve,
// maxSpeed, lutX, lutY }), or null/undefined if the profile has none.
function pushAccelCurve(curve) {
  desiredAccelCurve = curve || null;
  if (isConnected()) sendAccelCurve(port, desiredAccelCurve, desiredDpi);
}

// Dashboard Start/Stop. active=false pushes the device back to pure
// passthrough (no transforms applied), independent of the pushed config.
function setActive(active) {
  desiredActive = !!active;
  if (isConnected()) pushActive(port, desiredActive);
}

// cb is called with a live-sens-shaped object (see CMD.TELEMETRY in onFrame())
// on every PROTO_CMD_TELEMETRY frame — electron.cjs relays it to the renderer
// on the same 'live-sens' channel driver mode's stdout parsing already uses.
function onTelemetry(cb) {
  telemetryCallback = cb;
}

module.exports = { start, pushSettings, pushAccelCurve, setActive, isConnected, onTelemetry };
