/*
    Original: boot.h, bootscreen functions, 2014, rok.krajnc@gmail.com
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the boot screen. */

#ifndef __BIGMIG_BOOT_H__
#define __BIGMIG_BOOT_H__


//// defines ////
#define BM_SCREEN_WIDTH    640
#define BM_SCREEN_HEIGHT   256
#define BM_SCREEN_SIZE     BM_SCREEN_WIDTH * BM_SCREEN_HEIGHT
#define BM_SCREEN_MEM_SIZE 2*BM_SCREEN_SIZE/8
#define BM_SCREEN_ADDRESS  0x80000
#define BM_SCREEN_BPL1     0x80000
#define BM_SCREEN_BPL2     0x85000


#define BM_LOGO_WIDTH      208
#define BM_LOGO_HEIGHT     32
#define BM_LOGO_OFFSET     (64*BM_SCREEN_WIDTH/8+24)
#define BM_LOGO_LSKIP      (BM_SCREEN_WIDTH-BM_LOGO_WIDTH)/8
#define BM_LOGO_SIZE       0x680
#define BM_LOGO_FILE       "MINIMIG.ART"   /* the ART/BAL/COP assets are shared media on the card, not code */

#define BM_BALL_SIZE       0x4000
#define BM_BALL_ADDRESS    0x8a000
#define BM_BALL_FILE       "MINIMIG.BAL"

#define BM_COPPER_SIZE     0x35c
#define BM_COPPER_ADDRESS  0x8e680
#define BM_COPPER_FILE     "MINIMIG.COP"

#define BM_BLITS           64

//// functions ////
void bigmig_BootInit();
void bigmig_BootPrintEx(const char * str);
void bigmig_BootHome();

#define bigmig_BootPrint(text) printf("%s\n", text)

#endif // __BIGMIG_BOOT_H__

