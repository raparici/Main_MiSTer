/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the OSD page states, included into menu.cpp's state enum. */

	MENU_BIGMIG_MAIN1,
	MENU_BIGMIG_MAIN2,
	MENU_BIGMIG_ADFFILE_SELECTED,
	MENU_BIGMIG_LOADCONFIG1,
	MENU_BIGMIG_LOADCONFIG2,
	MENU_BIGMIG_SAVECONFIG1,
	MENU_BIGMIG_SAVECONFIG2,
	MENU_BIGMIG_EMU68A9_1,
	MENU_BIGMIG_EMU68A9_2,
	MENU_BIGMIG_CHIPSET1,
	MENU_BIGMIG_CHIPSET2,
	MENU_BIGMIG_ROMFILE_SELECTED,
	MENU_BIGMIG_EXTROMFILE_SELECTED,
	MENU_BIGMIG_DISK1,
	MENU_BIGMIG_DISK2,
	MENU_BIGMIG_HDFFILE_SELECTED,
	MENU_BIGMIG_VIDEO1,
	MENU_BIGMIG_VIDEO2,
	MENU_BIGMIG_MT32PI_1,
	MENU_BIGMIG_MT32PI_2,
	MENU_BIGMIG_UPDATE_START,    /* draw "Checking...", fork the checker                */
	MENU_BIGMIG_UPDATE_WAIT,
	MENU_BIGMIG_UPDATE_RESULT,   /* the result / confirm page                          */
	MENU_BIGMIG_UPDATE_INPUT,    /* its input handler (must follow RESULT)             */
	MENU_BIGMIG_UPDATE_RUN,
	MENU_BIGMIG_UPDATE_RUN2,     /* waitpid + restore the OSD                          */
	MENU_BIGMIG_JIT1,            /* the JIT Settings page                              */
	MENU_BIGMIG_JIT2,            /* its input handler (must follow JIT1)               */
#ifdef BIGMIG_DE25
#endif
#ifdef BIGMIG_DE25
	MENU_BIGMIG_3DX2_1,          /* the 3Dx2 GPU page                                  */
	MENU_BIGMIG_3DX2_2,          /* its input handler (must follow 3DX2_1)             */
#endif
#ifdef BIGMIG_DE25
	MENU_BIGMIG_ZEROLAG1,        /* the confirm page (draw; redrawn each second)       */
	MENU_BIGMIG_ZEROLAG2,        /* its input handler (must follow ZEROLAG1)           */
	MENU_BIGMIG_ZEROLAG3,        /* the answer shown until the key is released         */
#endif
