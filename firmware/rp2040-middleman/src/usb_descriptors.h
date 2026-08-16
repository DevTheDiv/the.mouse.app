#ifndef USB_DESCRIPTORS_H_
#define USB_DESCRIPTORS_H_

#include <stdbool.h>
#include <stdint.h>

// Clones the real mouse's own HID report descriptor onto the device side —
// desc/len as captured directly from tuh_hid_mount_cb(), verbatim, no
// reinterpretation. Patches the config descriptor's declared report
// descriptor length to match. Returns false (descriptor left unchanged) if
// len is 0 or exceeds the reserved buffer — callers must NOT treat the real
// mouse's parsed field layout as valid for the device-side report shape in
// that case, since the PC would never be told about it; see main.c's
// tuh_hid_mount_cb(), which forces the layout back to the same boot-mouse
// safety-net shape used here on failure, so the two always agree.
bool usbd_set_hid_report_descriptor(const uint8_t *desc, uint16_t len);

#endif /* USB_DESCRIPTORS_H_ */
