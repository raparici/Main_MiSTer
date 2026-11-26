/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the USB / input watchdog. */

#pragma once
#include <stdint.h>

struct input_event;      // <linux/input.h>; a pointer is all the hooks need

extern int usbwd_src;   // input.cpp: the pool slot whose event is being processed (-1 = none)

void usbwd_init(void);                              // state 0, once
void usbwd_devices_closed(void);                    // top of state 1: every close-all converges here
void usbwd_device_opened(int slot, int fd, const char *devname, const char *name, const char *sysfs,
                         uint16_t vid, uint16_t pid, uint16_t bustype, int is_mouse);
void usbwd_heartbeat_candidate(const char *devname, const char *name, uint16_t vid, uint16_t pid, uint16_t bustype);

// per poll round -- returns 1 when input_test() must close every device and reopen (state 1)
int  usbwd_tick(int osd_visible);
void usbwd_drain_capped(int iterations);      // the bounded drain in input_test() hit its cap

// per event
void usbwd_event(int slot, const struct input_event *ev);
void usbwd_mouse_packet(int slot);
int  usbwd_osd_filter(uint16_t code, int value);    // 1 = drop this OSD-bound key event
void usbwd_error_revent(int slot, int revents);     // the caller closes the fd

void usbwd_osdkey_set(uint32_t c);
void usbwd_osdkey_got(uint32_t c);
