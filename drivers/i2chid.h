/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef I2CHID_H
#define I2CHID_H

/*
 * Touchpads and touchscreens on I2C (HID over I2C): what most laptops since
 * ~2015 have (Synaptics, ELAN, ALPS, Cirque, Wacom, Goodix...), behind the
 * DesignWare I2C controllers of Intel (LPSS) and AMD. Found at boot from
 * the ACPI tables; read by polling (mouse_read).
 */

void i2chid_init(void);
void i2chid_poll(void);
/* the i-th one: "Synaptics precision touchpad (I2C HID 06cb:7e7e)", and 1 for
 * a touchpad (or a mouse), 2 for a touchscreen; 0 if there are not that many */
int  i2chid_describe(int i, char* out, int cap);

#endif
