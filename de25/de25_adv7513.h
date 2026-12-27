/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* The DE25-Nano's ADV7513 transport for Main's HDMI packets (de25_adv7513.cpp). */

#ifndef DE25_ADV7513_H
#define DE25_ADV7513_H

#include <stdint.h>

/* One SMBus byte operation on the HDMI I2C bus, through the core's board I2C services (LW 0x1_0480, 'I2C2').
   addr7 = the 7-bit slave: 0x39 the ADV7513 main map (reads, and writes of 0x40 / 0x4A / 0x96 / 0xC4 / 0xC9 only;
   the fabric refuses the rest), 0x38 its packet memory, 0x3F its EDID memory. Each waits for the bus (~3 ms at the
   framework's 10 kHz). Return: the byte read / 0 written, or -1 (no block, busy, refused, NACK, timeout). */
int de25_adv_read(uint8_t addr7, uint8_t reg);
int de25_adv_write(uint8_t addr7, uint8_t reg, uint8_t val);

#endif
