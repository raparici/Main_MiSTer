/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* The DE25-Nano's ADV7513 for Main's HDMI packets (SPD / FreeSync InfoFrame), through the fabric's board I2C services. */

/*
 * On the DE10 Main reaches the ADV7513 over an HPS I2C controller the framework routes through the fabric, and
 * video.cpp writes the chip's packet memory itself (the SPD InfoFrame that tells a FreeSync display the source does
 * VRR).  On the DE25-Nano that bus reaches the fabric only: the framework's board I2C services (LW 0x1_0480) are its
 * one master and own the chip's set-up.  Their passthrough, which the fan controller uses too (de25_fan.cpp), takes
 * at the ADV7513 (0x39) reads and the writes upstream's video.cpp makes outside its set-up table (0x40, 0x4A, 0x96,
 * 0xC4, 0xC9), and the packet / EDID memories (0x38 / 0x3F).  This file is the transport; video.cpp's packet code
 * above it is upstream's.
 */

#include <stdio.h>
#include <unistd.h>
#include <stdint.h>

#include "../fpga_io.h"
#include "de25_adv7513.h"

#define I2C_BLK      0x00010480u   // LW offset of the board I2C services (de25_fan.cpp's)
#define R_MAGIC      0x00u
#define R_STATUS     0x04u
#define R_CMD        0x08u
#define R_RESULT     0x0Cu
#define I2C2_MAGIC   0x49324332u

static uint32_t rd(uint32_t o) { return fpga_core_read(I2C_BLK + o); }
static void wr(uint32_t o, uint32_t v) { fpga_core_write(I2C_BLK + o, v); }

/* One passthrough command, waited for (de25_fan.cpp's pt_write, plus reads); -1 on any failure. The fan's 1 Hz loop
   may have a non-waiting write in flight: wait for "busy" to clear first, as it does. */
static int pt(uint32_t cmd)
{
	static int present = -1;
	if (present < 0) present = (rd(R_MAGIC) == I2C2_MAGIC);
	if (!present) return -1;
	for (int i = 0; i < 200 && (rd(R_STATUS) & (1u << 15)); i++) usleep(1000);
	if (rd(R_STATUS) & (1u << 15)) return -1;
	uint32_t n0 = rd(R_RESULT) >> 24;
	wr(R_CMD, cmd);
	for (int i = 0; i < 300; i++)
	{
		uint32_t r = rd(R_RESULT);
		if ((r >> 24) != n0) return (r & 0x300) ? -1 : (int)(r & 0xFF);
		usleep(1000);
	}
	return -1;
}

int de25_adv_read(uint8_t addr7, uint8_t reg)
{
	return pt((1u << 30) | ((uint32_t)(addr7 & 0x7F) << 16) | ((uint32_t)reg << 8));
}

int de25_adv_write(uint8_t addr7, uint8_t reg, uint8_t val)
{
	return pt(((uint32_t)(addr7 & 0x7F) << 16) | ((uint32_t)reg << 8) | val) < 0 ? -1 : 0;
}
