/*
    Main_MiSTer menu.cpp: Alexey Melnikov (Sorgelig) and the MiSTer contributors
    Copyright 2005, 2006, 2007 Dennis van Weeren
    Copyright 2008, 2009 Jakub Bednarski
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the OSD pages, included into menu.cpp's HandleUI(). */

	case MENU_BIGMIG_MAIN1:
#ifdef BIGMIG_DE25
#else
#endif
#ifdef BIGMIG_DE25
		menumask = 0x7DBC0;
#else
		menumask = 0x7EFC0;
#endif
		{
			static char coretitle[32];
#ifdef BIGMIG_DE25
			int mc = emu68_de25_host_temp_mc();
			if (mc < 0) mc = 0;
			snprintf(coretitle, sizeof(coretitle), "%s (%s) %d.%dC", user_io_get_core_name(),
			         bigmig_video_mode_tag(de25_scaler_fb_active() && !video_fb_state()),
			         mc / 1000, (mc % 1000) / 100);
#else
			snprintf(coretitle, sizeof(coretitle), "%s (%s)", user_io_get_core_name(),
			         bigmig_video_mode_tag(current_video_info.fb_en && !video_fb_state()));
#endif
			OsdSetTitle(coretitle, OSD_ARROW_RIGHT | OSD_ARROW_LEFT);
		}
#ifdef BIGMIG_DE25
#endif
		if (menusub == 9)
		{
#ifdef BIGMIG_DE25
			helptexts[HELPTEXT_BIGMIG_EMU68] = bigmig_helptext_3dx2;
#else
			helptexts[HELPTEXT_BIGMIG_EMU68] = bigmig_helptext_3dgpu;
#endif
			helptext_idx = HELPTEXT_BIGMIG_EMU68;
		}
		else
			helptext_idx = HELPTEXT_MAIN;


		while (1)
		{
			if (!menusub) firstmenu = 0;
			adjvisible = 0;
			// floppy drive info
			// We display a line for each drive that's active
			// in the config file, but grey out any that the FPGA doesn't think are active.
			// We also print a help text in place of the last drive if it's inactive.
			for (int i = 0; i < 4; i++)
			{
				if (i == bigmig_config.floppy.drives + 1) MenuWrite(i, " KP +/- to add/remove drives", 0, 1);
				else
				{
					strcpy(s, " dfx: ");
					s[3] = i + '0';
					if (i <= drives)
					{
						menumask |= (1 << i);	// Make enabled drives selectable

						if (df[i].status & DSK_INSERTED) // floppy disk is inserted
						{
							char *p;
							if ((p = strrchr(df[i].name, '/')))
							{
								p++;
							}
							else
							{
								p = df[i].name;
							}

							int len = strlen(p);
							if (len > 22) len = 21;
							strncpy(&s[6], p, len);
							s[6 + len] = ' ';
							s[6 + len + 1] = 0;
							s[6 + len + 2] = 0;
							if (!(df[i].status & DSK_WRITABLE)) s[6 + len + 1] = '\x17'; // padlock icon for write-protected disks
						}
						else // no floppy disk
						{
							strcat(s, "* no disk *");
						}
					}
					else if (i <= bigmig_config.floppy.drives)
					{
						strcat(s, "* active after reset *");
					}
					else
					{
						strcpy(s, "");
					}
					MenuWrite(i, s, menusub == (uint32_t)i, (i > drives) || (i > bigmig_config.floppy.drives));
				}
			}

			m = 4;

			strcpy(s,      " Joystick Swap:          ");
			strcat(s, (bigmig_config.autofire & 0x8) ? BM_OSD_VAL(" On", " ON") : BM_OSD_VAL("Off", "OFF"));
			MenuWrite(m++, s, menusub == 6, 0);

			MenuWrite(m++, " Drives                    \x16", menusub == 7, 0);
#ifdef BIGMIG_DE25
			MenuWrite(m++, " " BIGMIG_EMU68_NAME "                  \x16", menusub == 8, 0);
			MenuWrite(m++, " 3Dx2 GPU                  \x16", menusub == 9, 0);
			MenuWrite(m++, " System                    \x16", menusub == 11, 0);
			MenuWrite(m++, " Audio & Video             \x16", menusub == 12, 0);
#else
			MenuWrite(m++, " Emu68-A9                  \x16", menusub == 8, 0);
			strcpy(s, " 3D GPU Wait: ");
			{
				char a3v[16];
				bigmig_a3d_wait_value(a3v, sizeof(a3v));
				strcat(s, a3v);
			}
			MenuWrite(m++, s, menusub == 9, 0);
			MenuWrite(m++, " System                    \x16", menusub == 10, 0);
			MenuWrite(m++, " Audio & Video             \x16", menusub == 11, 0);
#endif
			if (spi_uio_cmd16(UIO_GET_OSDMASK, 0) & 1)
			{
#ifdef BIGMIG_DE25
				menumask |= 0x2000;
				MenuWrite(m++, " MT32-pi                   \x16", menusub == 13);
#else
				menumask |= 0x1000;
				MenuWrite(m++, " MT32-pi                   \x16", menusub == 12);
#endif
			}

#ifndef BIGMIG_DE25
			MenuWrite(m++);
			menumask &= ~0x2000u;
#endif
#ifdef BIGMIG_DE25
#endif
			MenuWrite(m++, " Load configuration        \x16", menusub == 14, 0);
			MenuWrite(m++, " Save configuration        \x16", menusub == 15, 0);
			MenuWrite(m++, " Check Updates             \x16", menusub == 16, 0);

#ifdef BIGMIG_DE25
#else
#endif
			while (m < 14) MenuWrite(m++);
			MenuWrite(m++, " Reset", menusub == 17, 0);
			MenuWrite(m, STD_EXIT, menusub == 18, 0);

			if (!adjvisible) break;
			firstmenu += adjvisible;
		}
		bigmig_page_note_draw(MENU_BIGMIG_MAIN1);

		menustate = MENU_BIGMIG_MAIN2;
		parentstate = MENU_BIGMIG_MAIN1;

		if (!mgl->done)
		{
			if (mgl->item[mgl->current].index < 4)
			{
				menusub = mgl->item[mgl->current].index;
				menustate = MENU_BIGMIG_ADFFILE_SELECTED;
				break;
			}
		}
		break;

	case MENU_BIGMIG_MAIN2:
		if (bigmig_page_note_due(MENU_BIGMIG_MAIN1)) menustate = MENU_BIGMIG_MAIN1;
		if (menu) menustate = MENU_NONE1;
		else if (plus && (bigmig_config.floppy.drives < 3) && menusub < 4)
		{
			bigmig_config.floppy.drives++;
			bigmig_ConfigFloppy(bigmig_config.floppy.drives, bigmig_config.floppy.speed);
			menustate = MENU_BIGMIG_MAIN1;
		}
		else if (minus && (bigmig_config.floppy.drives > 0) && menusub < 4)
		{
			bigmig_config.floppy.drives--;
			bigmig_ConfigFloppy(bigmig_config.floppy.drives, bigmig_config.floppy.speed);
			menustate = MENU_BIGMIG_MAIN1;
		}
		else if (select || recent || minus || plus)
		{
			if (menusub < 4)
			{
				ioctl_index = 0;
				if (df[menusub].status & DSK_INSERTED) // eject selected floppy
				{
					df[menusub].status = 0;
					FileClose(&df[menusub].file);
					menustate = MENU_BIGMIG_MAIN1;
				}
				else
				{
					df[menusub].status = 0;
					fs_Options = SCANO_DIR;
					fs_MenuSelect = MENU_BIGMIG_ADFFILE_SELECTED;
					fs_MenuCancel = MENU_BIGMIG_MAIN1;
					strcpy(fs_pFileExt, "ADF");
#ifdef BIGMIG_DE25
					/* DE25: SelectFile with five arguments, so recent_idx keeps its default (-1); the DE10
					   passes 0 as the sixth, the recent-file index of upstream's Release 20260912. */
#endif
#ifdef BIGMIG_DE25
					if (select) SelectFile(Selected_F[menusub], "ADF", fs_Options, fs_MenuSelect, fs_MenuCancel);
#else
					if (select) SelectFile(Selected_F[menusub], "ADF", fs_Options, fs_MenuSelect, fs_MenuCancel, 0);
#endif
					else if (recent_init(0)) menustate = MENU_RECENT1;
				}
			}
			else if (menusub == 6)
			{
				bigmig_config.autofire ^= 0x8;
				menustate = MENU_BIGMIG_CHIPSET1;
				bigmig_ConfigAutofire(bigmig_config.autofire, 0x8);
#ifndef BIGMIG_DE25
				menustate = MENU_BIGMIG_MAIN1;
			}
			else if (menusub == 9)
			{
				bigmig_config.a3d_wait_exact = bigmig_config.a3d_wait_exact ? 0u : 1u;
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_MAIN1, "3D GPU Wait", ack);
				}
#endif
				menustate = MENU_BIGMIG_MAIN1;
			}
#ifdef BIGMIG_DE25
#endif
			else if (select)
			{
				if (menusub == 7)                     /* CD & HDD / Drives */
				{
					menustate = MENU_BIGMIG_DISK1;
					menusub = 0;
				}
				else if (menusub == 8)
				{
					menustate = MENU_BIGMIG_EMU68A9_1;
					menusub = 0;
				}
#ifdef BIGMIG_DE25
#else
#endif
#ifdef BIGMIG_DE25
				else if (menusub == 9)                /* 3Dx2 GPU (BigMig-DE25 3dx2; " 3D GPU Wait" until then) */
				{
					menustate = MENU_BIGMIG_3DX2_1;
					menusub = 0;
				}
				else if (menusub == 11)
#else
				else if (menusub == 10)
#endif
				{
					menustate = MENU_BIGMIG_CHIPSET1;
					menusub = 0;
				}
#ifdef BIGMIG_DE25
				else if (menusub == 12)
#else
				else if (menusub == 11)
#endif
				{
					menustate = MENU_BIGMIG_VIDEO1;
					menusub = 0;
				}
#ifdef BIGMIG_DE25
				else if (menusub == 13)
#else
				else if (menusub == 12)
#endif
				{
					menusub = 0;
					menustate = MENU_BIGMIG_MT32PI_1;
				}
#ifdef BIGMIG_DE25
#else
#endif
				else if (menusub == 14)
				{
					menusub = 0;
					menustate = MENU_BIGMIG_LOADCONFIG1;
				}
				else if (menusub == 15)
				{
					menusub = 0;
					menustate = MENU_BIGMIG_SAVECONFIG1;
				}
				else if (menusub == 16)
				{
					menusub = 0;
					menustate = MENU_BIGMIG_UPDATE_START;
				}
				else if (menusub == 17)
				{
					menustate = MENU_NONE1;
					OsdDisable();
					bigmig_reset();
				}
				else if (menusub == 18)
				{
					menustate = MENU_NONE1;
				}
			}
		}
		else if (c == KEY_BACKSPACE) // eject all floppies
		{
			for (int i = 0; i <= drives; i++) df[i].status = 0;
			menustate = MENU_BIGMIG_MAIN1;
		}
		else if (right)
		{
			menustate = MENU_COMMON1;
			menusub = 0;
		}
		else if (left)
		{
			menustate = MENU_MISC1;
			menusub = 3;
		}
		break;

	case MENU_BIGMIG_ADFFILE_SELECTED:
		if (!mgl->done)
		{
			const char *p = mgl->item[mgl->current].path;
			if (p[0] == '/') snprintf(selPath, sizeof(selPath), "%s", p);
			else if (p[0] == '.' && p[1] == '.') snprintf(selPath, sizeof(selPath), "%s/%s", getRootDir(), p);
			else snprintf(selPath, sizeof(selPath), "%s/%s", HomeDir(), p);
			// Update /tmp/ files to reflect the actual file being loaded by MGL
			if (cfg.log_file_entry)
			{
				const char *fname = strrchr(selPath, '/');
				MakeFile("/tmp/FULLPATH", selPath);
				MakeFile("/tmp/CURRENTPATH", fname ? fname + 1 : selPath);
				MakeFile("/tmp/FILESELECT", "selected");
			}
		}
		memcpy(Selected_F[menusub], selPath, sizeof(Selected_F[menusub]));
		if (mgl->done) recent_update(SelectedDir, selPath, SelectedLabel, 0);
		InsertFloppy(&df[menusub], selPath);
		if (menusub < drives) menusub++;
		menustate = MENU_BIGMIG_MAIN1;
		if (!mgl->done)
		{
			mgl->state = 3;
			menustate = MENU_NONE1;
		}
		break;

	case MENU_BIGMIG_LOADCONFIG1:
		helptext_idx = 0;
		if (parentstate != menustate) menumask = 0x400;

		parentstate = menustate;
		OsdSetTitle("Load config", 0);

		m = 0;
		OsdWrite(m++, "", 0, 0);
		OsdWrite(m++, " Startup config:");
		for (uint i = 0; i < 10; i++)
		{
			const char *info = bigmig_get_cfg_info(i, menusub != i);
			static char name[128];

			if (info)
			{
				menumask |= 1 << i;
				sprintf(name, "  %s", strlen(info) ? info : "NO INFO");
				char *p = strchr(name, '\n');
				if (p) *p = 0;
				OsdWrite(m++, name, menusub == i);

				if (menusub == i && p)
				{
					sprintf(name, "  %s", strchr(info, '\n') + 1);
					OsdWrite(m++, name, 1, !(menumask & (1 << i)));
				}
			}

			if (!i)
			{
				OsdWrite(m++, "", 0, 0);
				m = 4;
				OsdWrite(m++, " Other configs:");
			}
		}

		while (m < OsdGetSize() - 1) OsdWrite(m++);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 10, 0);

		menustate = MENU_BIGMIG_LOADCONFIG2;
		break;

	case MENU_BIGMIG_LOADCONFIG2:
		if (down)
		{
			if (menusub < 9) menusub++;
			menustate = MENU_BIGMIG_LOADCONFIG1;
		}
		else if (select)
		{
			if (menusub < 10)
			{
				tk_mark("menu: LOADCONFIG2 select, about to OsdDisable");
				OsdDisable();
				tk_mark("menu: OsdDisable done, calling bigmig_cfg_load");
				bigmig_cfg_load(menusub, 0);
				tk_mark("menu: bigmig_cfg_load RETURNED, setting MENU_NONE1");
				menustate = MENU_NONE1;
			}
			else
			{
				menustate = MENU_BIGMIG_MAIN1;
				menusub = 14;
			}
		}
		if (menu || left)
		{
			menustate = MENU_BIGMIG_MAIN1;
			menusub = 14;
		}
		break;

	case MENU_BIGMIG_SAVECONFIG1:
		helptext_idx = 0;
		menumask = 0x7ff;
		parentstate = menustate;
		OsdSetTitle("Save config", 0);

		m = 0;
		OsdWrite(m++, "", 0, 0);
		OsdWrite(m++, " Startup config:");
		for (uint i = 0; i < 10; i++)
		{
			const char *info = bigmig_get_cfg_info(i, menusub != i);
			static char name[128];

			if (info)
			{
				sprintf(name, "  %s", strlen(info) ? info : "NO INFO");
				char *p = strchr(name, '\n');
				if (p) *p = 0;
				OsdWrite(m++, name, menusub == i);
				if (menusub == i && p)
				{
					sprintf(name, "  %s", strchr(info, '\n') + 1);
					OsdWrite(m++, name, 1);
				}
			}
			else
			{
				OsdWrite(m++, "  < EMPTY >", menusub == i);
			}

			if (!i)
			{
				OsdWrite(m++, "", 0, 0);
				m = 4;
				OsdWrite(m++, " Other configs:");
			}
		}

		while (m < OsdGetSize() - 1) OsdWrite(m++);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 10, 0);

		menustate = MENU_BIGMIG_SAVECONFIG2;
		break;

	case MENU_BIGMIG_SAVECONFIG2:
		if (select)
		{
			int fastcfg = ((bigmig_config.memory >> 4) & 0x03) | ((bigmig_config.memory & 0x80) >> 5);
			sprintf(bigmig_config.info, "%s/%s/%s%s %s%s%s%s%s%s\n",
				(bigmig_config.cpu & BIGMIG_CPU_EMU68)
				    ? (bigmig_config.cpu_model == 2 ? "060"
				       : (bigmig_config.cpu_model ? "040" : "020"))
				    : config_cpu_msg[bigmig_config.cpu & 0x03] + 2,
				bigmig_chipset_msg[(bigmig_config.chipset >> 2) & 7],
				bigmig_config.chipset & BIGMIG_CHIPSET_NTSC ? "N" : "P",
				((bigmig_config.ide_cfg & 1) && (bigmig_config.hardfile[0].cfg ||
					bigmig_config.hardfile[1].cfg ||
					bigmig_config.hardfile[2].cfg ||
					bigmig_config.hardfile[3].cfg)) ? "/HD" : "",
				bigmig_memory_chip_msg[bigmig_config.memory & 0x03],
				(bigmig_config.cpu & BIGMIG_CPU_EMU68) ? "+" : (fastcfg ? "+" : ""),
#ifdef BIGMIG_DE25
				(bigmig_config.cpu & BIGMIG_CPU_EMU68) ? BIGMIG_FAST_TOTAL_MSG
#else
				(bigmig_config.cpu & BIGMIG_CPU_EMU68) ? "264M"
#endif
				                                       : (fastcfg ? bigmig_memory_fast_msg[fastcfg] : ""),
				(bigmig_config.cpu & BIGMIG_CPU_EMU68) ? "" : (((bigmig_config.memory >> 2) & 0x03) ? "+" : ""),
				(bigmig_config.cpu & BIGMIG_CPU_EMU68) ? "" : (((bigmig_config.memory >> 2) & 0x03) ? bigmig_memory_slow_msg[(bigmig_config.memory >> 2) & 0x03] : ""),
				(bigmig_config.memory & 0x40) ? " HRT" : ""
			);

			char *p = strrchr(bigmig_config.kickstart, '/');
			if (!p) p = bigmig_config.kickstart;
			else p++;

			strncat(bigmig_config.info, p, sizeof(bigmig_config.info) - strlen(bigmig_config.info) - 1);
			bigmig_config.info[sizeof(bigmig_config.info) - 1] = 0;

			if (menusub<10) bigmig_cfg_save(menusub);
			menustate = MENU_BIGMIG_MAIN1;
			menusub = 15;
		}
		else
		if (menu || left) // exit menu
		{
			menustate = MENU_BIGMIG_MAIN1;
			menusub = 15;
		}
		break;

	case MENU_BIGMIG_EMU68A9_1:
		helptext_idx = HELPTEXT_BIGMIG_EMU68;
		helptexts[HELPTEXT_BIGMIG_EMU68] = bigmig_helptext_emu68;
#ifdef BIGMIG_DE25
		/* DE25 (Ruben Aparicio (@raparici)): " M68K Mode", then the " PPC" row (Emu68's PowerPC on cpu3) at index 1;
		   JIT Settings .. Chip Cache are 2 .. 8, Reset 9 (bit 0x200, set only at its row), Back 10.  The writes into
		   this page are `menusub = 0` (M68K Mode) and `menusub = 2` ("JIT Settings", from the JIT page). */
		menumask = 0x5FF;   /* 10 selectable: M68K Mode .. Chip Cache, and Back; bit 9 (Reset) is set below
		                       only while a reset is pending, so the cursor cannot reach a row the page did not draw. */
#else
		menumask = 0x5FF;
#endif
#ifdef BIGMIG_DE25
		OsdSetTitle(BIGMIG_EMU68_NAME);
#else
		OsdSetTitle("Emu68-A9");
#endif
		parentstate = menustate;

		m = 0;
		OsdWrite(m++, "", 0, 0);
#ifdef BIGMIG_DE25
		strcpy(s, " M68K Mode : ");   /* 13 glyphs, the colon column kept */
#else
		strcpy(s, " Mode      : ");
#endif
		strcat(s, config_emu68_mode_msg[emu68_mode_idx(bigmig_config.cpu_model)]);
#ifndef BIGMIG_DE25
		if (emu68_mode_idx(bigmig_config.cpu_model) == 1) strcat(s, " (Default)");
#endif
#ifdef BIGMIG_DE25
#endif
		OsdWrite(m++, s, menusub == 0, 0);
#ifdef BIGMIG_DE25
		/* PPC: OFF (Default) / ON, always drawn, saved with the config slot.  Not live: the row publishes feats2 bit 20,
		   which arms the Reset row; the launch turns it into bm25_cpu3=ppc.  A DE25-only row: plain literals. */
		strcpy(s, " PPC       : ");
		strcat(s, bigmig_config.ppc_on == 1u ? "ON" : "OFF (Default)");
		OsdWrite(m++, s, menusub == 1, 0);
#endif
		snprintf(s, sizeof(s), " JIT Settings %-13.13s\x16", bigmig_jit_preset_short(bigmig_jit_preset_idx()));
#ifdef BIGMIG_DE25
		OsdWrite(m++, s, menusub == 2, 0);
#else
		OsdWrite(m++, s, menusub == 1, 0);
#endif
		strcpy(s, " 68882     : ");
		strcat(s, bigmig_config.cpu_model
		            ? (bigmig_config.cpu_model == 2 ? "ON (68060+)" : "ON (68040)")
		            : (bigmig_config.fpu_off ? "OFF" : "ON"));
#ifdef BIGMIG_DE25
		OsdWrite(m++, s, menusub == 3, 0);
#else
		OsdWrite(m++, s, menusub == 2, 0);
#endif
		strcpy(s, " FPU ROM   : ");
		strcat(s, (bigmig_config.cpu_model && !bigmig_config.fp_resident_off) ? "ON" : "OFF");
#ifdef BIGMIG_DE25
		OsdWrite(m++, s, menusub == 4, 0);
#else
		OsdWrite(m++, s, menusub == 3, 0);
#endif
		strcpy(s, " OMMX      : ");
		strcat(s, bigmig_config.ommx_on ? "ON (Default)" : "OFF");
#ifdef BIGMIG_DE25
		OsdWrite(m++, s, menusub == 5, 0);
#else
		OsdWrite(m++, s, menusub == 4, 0);
#endif
		strcpy(s, " Host Speed: ");
		strcat(s, bigmig_host_speed_label(bigmig_host_speed_idx()));
#ifdef BIGMIG_DE25
		OsdWrite(m++, s, menusub == 6, 0);
#else
		OsdWrite(m++, s, menusub == 5, 0);
#endif
		strcpy(s, " Chip Speed: ");
#ifdef BIGMIG_DE25
		strcat(s, bigmig_config.chip_compat ? "Compat" : "Fast (mirror)");
#else
		strcat(s, bigmig_config.chip_compat ? "Compat (68000)" : "Fast (AGA)");
#endif
#ifdef BIGMIG_DE25
		OsdWrite(m++, s, menusub == 7, 0);
#else
		OsdWrite(m++, s, menusub == 6, 0);
#endif
		strcpy(s, " Chip Cache: ");
		strcat(s, bigmig_config.dcache_off ? "OFF" : "ON");
#ifdef BIGMIG_DE25
		OsdWrite(m++, s, menusub == 8, 0);
#else
		OsdWrite(m++, s, menusub == 7, 0);
#endif
#ifndef BIGMIG_DE25
		strcpy(s, " MMU       : ");
		{
			char gmv[16];
			bigmig_gmmu_value(gmv, sizeof(gmv));
			strcat(s, gmv);
		}
		OsdWrite(m++, s, menusub == 8, 0);
#endif

#ifdef BIGMIG_DE25
#else
#endif
		OsdWrite(m++, "", 0, 0);
		if (emu68_reset_pending())
		{
#ifdef BIGMIG_DE25
			menumask |= 0x200u;
			OsdWrite(m++, " Reset (apply changes)", menusub == 9, 0);
		}

		for (int i = m; i < OsdGetSize() - 1; i++) OsdWrite(i, "", 0, 0);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 10, 0);
#else
			menumask |= 0x200u;
			OsdWrite(m++, " Reset (apply changes)", menusub == 9, 0);
		}

		for (int i = m; i < OsdGetSize() - 1; i++) OsdWrite(i, "", 0, 0);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 10, 0);
#endif
		bigmig_page_note_draw(MENU_BIGMIG_EMU68A9_1);

		menustate = MENU_BIGMIG_EMU68A9_2;
		break;

	case MENU_BIGMIG_EMU68A9_2:
		saved_menustate = MENU_BIGMIG_EMU68A9_1;
		if (bigmig_page_note_due(MENU_BIGMIG_EMU68A9_1)) menustate = MENU_BIGMIG_EMU68A9_1;
		if (select || minus || plus)
		{
			if (menusub == 0)
			{
#ifdef BIGMIG_DE25
				Info("68040: the DE25's only mode", 2500);
#else
				bigmig_config.cpu_model = (unsigned char)
				        ((emu68_mode_idx(bigmig_config.cpu_model) + 1) % EMU68_MODE_COUNT);
					bigmig_feats_publish();
				{
					static char mode_msg[40];
					snprintf(mode_msg, sizeof(mode_msg), "%s after the next Reset",
					         config_emu68_mode_msg[emu68_mode_idx(bigmig_config.cpu_model)]);
					Info(mode_msg, 2500);
				}
#endif
				menustate = MENU_BIGMIG_EMU68A9_1;
			}
#ifdef BIGMIG_DE25
			else if (menusub == 1)
			{
				/* PPC: OFF <-> ON (Enter, +/-): flip the byte, publish (feats2 bit 20), say when it applies.  Not live: the
				   Reset row appears, and "Reset (apply changes)" relaunches Emu68 with bm25_cpu3=ppc.  The note is the page's
				   ticker line (Info() draws nothing while a page is open). */
				bigmig_config.ppc_on = bigmig_config.ppc_on == 1u ? 0u : 1u;
				bigmig_feats_publish();
				bigmig_page_note(MENU_BIGMIG_EMU68A9_1, bigmig_config.ppc_on ? "PPC: ON after Reset"
				                                                             : "PPC: OFF after Reset", 2500);
				menustate = MENU_BIGMIG_EMU68A9_1;
			}
			else if (menusub == 2)
#else
			else if (menusub == 1)
#endif
			{
				menustate = MENU_BIGMIG_JIT1;
				menusub = 0;
			}
#ifdef BIGMIG_DE25
			else if (menusub == 3)
#else
			else if (menusub == 2)
#endif
			{
				if (bigmig_config.cpu_model)
					Info(bigmig_config.cpu_model == 2 ? "68060+: FPU always ON"
					                                   : "68040: FPU on-chip, always ON", 2500);
				else
				{
					bigmig_config.fpu_off = !bigmig_config.fpu_off;
					bigmig_feats_publish();
					Info(bigmig_config.fpu_off ? "68882 OFF after the next Reset"
					                            : "68882 ON after the next Reset", 2500);
				}
				menustate = MENU_BIGMIG_EMU68A9_1;
			}
#ifdef BIGMIG_DE25
			else if (menusub == 4)
#else
			else if (menusub == 3)
#endif
			{
				if (!bigmig_config.cpu_model)
					Info("68EC020 has no FPU: FPU ROM stays OFF", 2500);
				else
				{
					bigmig_config.fp_resident_off = !bigmig_config.fp_resident_off;
					bigmig_feats_publish();
					Info(bigmig_config.fp_resident_off ? "FPU ROM OFF after the next Reset"
					                                    : "FPU ROM ON after the next Reset", 2500);
				}
				menustate = MENU_BIGMIG_EMU68A9_1;
			}
#ifdef BIGMIG_DE25
			else if (menusub == 5)
#else
			else if (menusub == 4)
#endif
			{
				bigmig_config.ommx_on = !bigmig_config.ommx_on;
				bigmig_feats_publish();
				Info(bigmig_config.ommx_on ? "OMMX ON after the next Reset"
				                            : "OMMX OFF after the next Reset", 2500);
				menustate = MENU_BIGMIG_EMU68A9_1;
			}
#ifdef BIGMIG_DE25
			else if (menusub == 6)
#else
			else if (menusub == 5)
#endif
			{
				int n = bigmig_host_speed_count();
				int i = (bigmig_host_speed_idx() + 1) % n;
				int r = bigmig_host_speed_set(i);
				if (r == BIGMIG_HS_DEFERRED) emu68_reset_arm();
#ifdef BIGMIG_DE25
				bigmig_page_note(MENU_BIGMIG_EMU68A9_1,
				                 r == BIGMIG_HS_DEFERRED  ? "Host Speed: after Reset" :
				                 r == BIGMIG_HS_NO_DRIVER ? "Host Speed: no SiP call" : "Host Speed: applied",
				                 r == BIGMIG_HS_APPLIED ? 2500 : 4000);
#else
				bigmig_page_note(MENU_BIGMIG_EMU68A9_1,
				                 r == BIGMIG_HS_DEFERRED  ? "Host Speed: after Reset" :
				                 r == BIGMIG_HS_NO_DRIVER ? "Host Speed: no cpufreq" : "Host Speed: applied",
				                 r == BIGMIG_HS_APPLIED ? 2500 : 4000);
#endif
				menustate = MENU_BIGMIG_EMU68A9_1;
			}
#ifdef BIGMIG_DE25
			else if (menusub == 7)
#else
			else if (menusub == 6)
#endif
			{
#ifdef BIGMIG_DE25
				bigmig_config.chip_compat = !bigmig_config.chip_compat;
				bigmig_feats_publish();
				bigmig_page_note(MENU_BIGMIG_EMU68A9_1, bigmig_config.chip_compat ? "Compat: after Reset"
				                                                                  : "Fast (mirror): after Reset", 2500);
#else
				bigmig_config.chip_compat = !bigmig_config.chip_compat;
					bigmig_feats_publish();
				Info(bigmig_config.chip_compat ? "Chip Speed: Compat (68000) after Reset"
				                                : "Chip Speed: Fast (AGA) after Reset", 2500);
#endif
				menustate = MENU_BIGMIG_EMU68A9_1;
			}
#ifdef BIGMIG_DE25
			else if (menusub == 8)
#else
			else if (menusub == 7)
#endif
			{
				bigmig_config.dcache_off = !bigmig_config.dcache_off;
				bigmig_ConfigCPU(bigmig_config.cpu);
#ifdef BIGMIG_DE25
				if (!bigmig_config.chip_compat)
					bigmig_page_note(MENU_BIGMIG_EMU68A9_1, bigmig_config.dcache_off ? "Chip Cache OFF (no effect)"
					                                                                 : "Chip Cache ON (no effect)", 2500);
				else
#endif
				bigmig_page_note(MENU_BIGMIG_EMU68A9_1, bigmig_config.dcache_off ? "Chip Cache OFF (uncached)"
				                                                                 : "Chip Cache ON (cached)", 2500);
				menustate = MENU_BIGMIG_EMU68A9_1;
			}
#ifdef BIGMIG_DE25
			else if (menusub == 9 && emu68_reset_pending())
			{
				menustate = MENU_NONE1;
				OsdDisable();
				bigmig_reset();
			}
			else if (menusub == 10)
			{
				menustate = MENU_BIGMIG_MAIN1;
				menusub = 8;
			}
#else
			else if (menusub == 8)
			{
				bigmig_config.guest_mmu = bigmig_config.guest_mmu ? 0u : 1u;
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_EMU68A9_1, "MMU", ack);
				}
				emu68_reset_arm();
				menustate = MENU_BIGMIG_EMU68A9_1;
			}
			else if (menusub == 9 && emu68_reset_pending())
			{
				menustate = MENU_NONE1;
				OsdDisable();
				bigmig_reset();
			}
			else if (menusub == 10)
			{
				menustate = MENU_BIGMIG_MAIN1;
				menusub = 8;
			}
#endif
		}
		if (menu) menustate = MENU_NONE1;
		else if (back || left) { menustate = MENU_BIGMIG_MAIN1; menusub = 8; }
		break;

	case MENU_BIGMIG_JIT1:
		helptext_idx = HELPTEXT_BIGMIG_EMU68;
		helptexts[HELPTEXT_BIGMIG_EMU68] = bigmig_helptext_jit;
		if (!bigmig_jit_custom_valid()) bigmig_jit_custom_capture();
		menumask = 0x17FF;
		OsdSetTitle("JIT Settings");
		parentstate = menustate;
		bigmig_jit_live_t lv;
		bigmig_jit_live(&lv);
		bigmig_jit_preset_t lv_cfg;
		bigmig_jit_cfg_set(&lv_cfg);
		char lvb[24];
		static const char *const jm_short[BIGMIG_JITCACHE_CODE_COUNT] = { "Normal", "No cache", "Verify",
		                                                                   "Chip speed", "Verify+chip", "Normal", "Hard" };

		m = 0;
		OsdWrite(m++, "", 0, 0);
		strcpy(s, " Preset   : ");
		{
			int pi = bigmig_jit_sel_disp();
			if (lv.valid && memcmp(&lv.set, &lv_cfg, sizeof(lv_cfg)) != 0)
			{
				strcat(s, bigmig_jit_preset_short_name(pi));
				strcat(s, " (Guest)");
			}
			else strcat(s, config_jit_preset_msg[pi]);
		}
		OsdWrite(m++, s, menusub == 0, 0);
		OsdWrite(m++, "", 0, 0);
		strcpy(s, " Guest Req: ");
		if (lv.valid && lv.cacr_policy != (bigmig_guest_req_accept(bigmig_config.cacr_policy)
		                                   ? EMU68_CACR_VERIFY_DEPTH : EMU68_CACR_IGNORE))
		{
			strcat(s, config_guest_req_msg[lv.cacr_policy != EMU68_CACR_IGNORE ? 1 : 0]);
			strcat(s, " (Guest)");
		}
		else
			strcat(s, config_guest_req_msg[bigmig_guest_req_accept(bigmig_config.cacr_policy)]);
		OsdWrite(m++, s, menusub == 1, 0);
		strcpy(s, " JIT Cache: ");
#ifdef BIGMIG_DE25
		{
			int g = 0;
			const int c = emu68_de25_jit_cache_live(&g);
			const unsigned char cfg = bigmig_jitcache_canon(bigmig_config.jit_cache_off);
			if (c < 0)
				strcat(s, (lv.valid && lv.eff_cache == 2) ? "Verify (Guest)" : "n/a (DE25)");
			else if (g || (unsigned char)c != cfg)
			{
				strcat(s, jm_short[c < BIGMIG_JITCACHE_CODE_COUNT ? c : 0]);
				strcat(s, " (Guest)");
			}
			else
				strcat(s, config_jit_mode_msg[cfg]);
		}
#else
		if (lv.valid && lv.eff_cache != bigmig_jitcache_canon(bigmig_config.jit_cache_off))
		{
			strcat(s, jm_short[lv.eff_cache < BIGMIG_JITCACHE_CODE_COUNT ? lv.eff_cache : 0]);
			strcat(s, " (Guest)");
		}
		else
			strcat(s, config_jit_mode_msg[bigmig_jitcache_canon(bigmig_config.jit_cache_off)]);
#endif
		OsdWrite(m++, s, menusub == 2, 0);
		strcpy(s, " JIT Depth: ");
		if (lv.valid && (lv.flags & EMU68_LIVE_RB_TEMP_DEPTH))
		{
			snprintf(lvb, sizeof(lvb), "%u (Guest)",
			         (unsigned)config_jit_depth_val[lv.temp_depth_idx < JIT_DEPTH_COUNT ? lv.temp_depth_idx : 0]);
			strcat(s, lvb);
		}
		else if (lv.valid && lv.set.depth_idx != lv_cfg.depth_idx)
		{
			snprintf(lvb, sizeof(lvb), "%u (Guest)",
			         (unsigned)config_jit_depth_val[lv.set.depth_idx < JIT_DEPTH_COUNT ? lv.set.depth_idx : 0]);
			strcat(s, lvb);
		}
		else
			strcat(s, config_jit_depth_msg[(bigmig_config.jit_depth & 0x0Fu) >= JIT_DEPTH_COUNT ? 0
			                               : (bigmig_config.jit_depth & 0x0Fu)]);
		OsdWrite(m++, s, menusub == 3, 0);

		{
			unsigned pi = (bigmig_config.jit_depth >> 4) & 0x0Fu;
			if (pi >= IPL_POLL_COUNT) pi = 0;
			strcpy(s, " JIT Poll : ");
#ifdef BIGMIG_DE25
			(void)pi;
			strcat(s, "1 (DE25 fixed)");   /* every unit boundary: the DE10's "1 (slowest)", the shortest latency */
#else
			if (lv.valid && lv.set.poll_idx != pi)
			{
				snprintf(lvb, sizeof(lvb), "%u (Guest)",
				         (unsigned)config_ipl_poll_val[lv.set.poll_idx < IPL_POLL_COUNT ? lv.set.poll_idx : 0]);
				strcat(s, lvb);
			}
			else
			{
			strcat(s, config_ipl_poll_msg[pi]);
			if (config_ipl_poll_val[pi] == 32) strcat(s, " (Default)");
			else if (config_ipl_poll_val[pi] == 1) strcat(s, " (slowest)");
			}
#endif
			OsdWrite(m++, s, menusub == 4, 0);
		}
		strcpy(s, " Slow Chip: ");
		if (lv.valid && lv.set.chip_slow != bigmig_config.chip_slow)
		{
			if (lv.set.chip_slow) snprintf(lvb, sizeof(lvb), "SCS=%u (Guest)", (unsigned)lv.set.chip_slow);
			else                  snprintf(lvb, sizeof(lvb), "OFF (Guest)");
			strcat(s, lvb);
		}
		else
			strcat(s, config_chip_slow_msg[bigmig_config.chip_slow >= CHIP_SLOW_COUNT ? 0
			                               : bigmig_config.chip_slow]);
		OsdWrite(m++, s, menusub == 5, 0);
		strcpy(s, " Slow DBF : ");
		if (lv.valid && lv.set.dbf_slow != (bigmig_config.dbf_slow ? 1 : 0))
			strcat(s, lv.set.dbf_slow ? "ON (Guest)" : "OFF (Guest)");
		else
			strcat(s, bigmig_config.dbf_slow ? "ON (DBF)" : "OFF");
		OsdWrite(m++, s, menusub == 6, 0);
		strcpy(s, " CCRD scan: ");
		if (lv.valid && lv.set.ccr_idx != bigmig_config.ccr_scan_idx)
		{
			snprintf(lvb, sizeof(lvb), "%u (Guest)",
			         (unsigned)config_ccrd_val[lv.set.ccr_idx < CCR_SCAN_COUNT ? lv.set.ccr_idx : 0]);
			strcat(s, lvb);
		}
		else
			strcat(s, config_ccrd_msg[bigmig_config.ccr_scan_idx >= CCR_SCAN_COUNT ? 0
			                          : bigmig_config.ccr_scan_idx]);
		OsdWrite(m++, s, menusub == 7, 0);
		strcpy(s, " Blt Pace : ");
#ifdef BIGMIG_DE25
		if (!emu68_de25_jit_caps()) strcat(s, "n/a (DE25)");
		else strcat(s, config_blt_pace_msg[bigmig_blt_pace_canon(bigmig_config.blt_pace)]);
#else
		strcat(s, config_blt_pace_msg[bigmig_blt_pace_canon(bigmig_config.blt_pace)]);
#endif
		OsdWrite(m++, s, menusub == 8, 0);
		strcpy(s, " InnerLoop: ");
#ifdef BIGMIG_DE25
		if (!emu68_de25_jit_caps()) strcat(s, "n/a (DE25)");
		else strcat(s, bigmig_config.inloop_off == 1u ? "OFF" : "ON (Default)");
#else
		strcat(s, bigmig_config.inloop_off == 1u ? "OFF" : "ON (Default)");
#endif
		OsdWrite(m++, s, menusub == 9, 0);
		strcpy(s, " LCNT     : ");
#ifdef BIGMIG_DE25
		if (!emu68_de25_jit_live()) strcat(s, "n/a (DE25)");
		else
#endif
		{
			const unsigned ce = bigmig_lcnt_eff(bigmig_config.lcnt);
			unsigned k = 0;
			while (k < LCNT_COUNT && config_lcnt_val[k] != ce) k++;
			if (lv.valid && lv.lcnt && lv.lcnt != ce)
			{
				snprintf(lvb, sizeof(lvb), "%u (Guest)", (unsigned)lv.lcnt);
				strcat(s, lvb);
			}
			else if (k < LCNT_COUNT)
			{
				strcat(s, config_lcnt_msg[k]);
				if (config_lcnt_val[k] == BIGMIG_LCNT_DEFAULT) strcat(s, " (Default)");
			}
			else
			{
				snprintf(lvb, sizeof(lvb), "%u", ce);
				strcat(s, lvb);
			}
		}
		OsdWrite(m++, s, menusub == 10, 0);

		OsdWrite(m++, "", 0, 0);
		if (emu68_reset_pending())
		{
			menumask |= 0x800u;
			OsdWrite(m++, " Reset (apply changes)", menusub == 11, 0);
		}

		for (int i = m; i < OsdGetSize() - 1; i++) OsdWrite(i, "", 0, 0);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 12, 0);
		bigmig_page_note_draw(MENU_BIGMIG_JIT1);

		menustate = MENU_BIGMIG_JIT2;
		break;

	case MENU_BIGMIG_JIT2:
		saved_menustate = MENU_BIGMIG_JIT1;
		if (bigmig_page_note_due(MENU_BIGMIG_JIT1)) menustate = MENU_BIGMIG_JIT1;
		if (select || minus || plus)
		{
#ifdef BIGMIG_DE25
			const int bm25_caps = emu68_de25_jit_caps();
			const char *bm25_na = (menusub == 2 && !bm25_caps) ? "JIT Cache: fixed on DE25" :
			                      menusub == 4 ? "JIT Poll: fixed at 1 on DE25" :
			                      (menusub == 8 && !bm25_caps) ? "Blt Pace: fixed on DE25" :
			                      (menusub == 9 && !bm25_caps) ? "InnerLoop: fixed on DE25" :
			                      (menusub == 10 && !emu68_de25_jit_live()) ? "LCNT: fixed on DE25" : NULL;
			if (bm25_na)
			{
				bigmig_page_note(MENU_BIGMIG_JIT1, bm25_na, 2500);
				menustate = MENU_BIGMIG_JIT1;
			}
			else
#endif
			if (menusub == 0)
			{
				{
					int cur = bigmig_jit_sel_disp();
					if (cur == JIT_PRESET_CUSTOM) bigmig_jit_custom_capture();
					int nxt = (cur + 1) % JIT_PRESET_COUNT;
					if (nxt == JIT_PRESET_CUSTOM && !bigmig_jit_custom_valid()) bigmig_jit_custom_capture();
					bigmig_jit_preset_apply(nxt);
					bigmig_jit_sel_set(nxt);
					bigmig_feats_publish();
					emu68_set_jit_mode(bigmig_jitcache_fw_mode(bigmig_config.jit_cache_off));
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "Preset", ack);
				}
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 1)
			{
				bigmig_config.cacr_policy = bigmig_guest_req_store(!bigmig_guest_req_accept(bigmig_config.cacr_policy));
				bigmig_feats_publish();
#ifdef BIGMIG_DE25
				bigmig_page_note(MENU_BIGMIG_JIT1, "Guest Req: after Reset", 2500);
#else
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "Guest Req", ack);
				}
#endif
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 3)
			{
				unsigned char hi = bigmig_config.jit_depth & 0xF0u;   /* keep the IPL-poll half */
				unsigned char d  = bigmig_config.jit_depth & 0x0Fu;
				unsigned k = 0;
				while (k < JIT_DEPTH_COUNT && config_jit_depth_order[k] != d) k++;
				if (k >= JIT_DEPTH_COUNT) k = JIT_DEPTH_COUNT - 1u;   /* so the +1 below lands on entry 0 */
				k = (k + 1u) % JIT_DEPTH_COUNT;
				d = config_jit_depth_order[k];
				bigmig_config.jit_depth = (unsigned char)(hi | d);
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "JIT Depth", ack);
				}
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 4)
			{
				unsigned char lo = bigmig_config.jit_depth & 0x0Fu;   /* keep the depth half */
				unsigned char p  = (unsigned char)((bigmig_config.jit_depth >> 4) & 0x0Fu);
				if (p >= IPL_POLL_COUNT) p = 0;
				p = (unsigned char)((p + 1) % IPL_POLL_COUNT);
				bigmig_config.jit_depth = (unsigned char)((p << 4) | lo);
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "JIT Poll", ack);
				}
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 2)
			{
				static const unsigned char order[] = { 0, BIGMIG_JITCACHE_HARD, 2 };
				const unsigned n_order = (unsigned)(sizeof(order) / sizeof(order[0]));
				unsigned char cur = bigmig_jitcache_canon(bigmig_config.jit_cache_off);
				unsigned i = 0; while (i < n_order && order[i] != cur) i++;
				if (i >= n_order) i = 0;
				i = (unsigned)((i + 1) % n_order);
				bigmig_config.jit_cache_off = order[i];
				emu68_set_jit_mode(bigmig_jitcache_fw_mode(bigmig_config.jit_cache_off));
#ifdef BIGMIG_DE25
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "JIT Cache", ack);
				}
#endif
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 5)
			{
				unsigned char c = bigmig_config.chip_slow;
				if (c >= CHIP_SLOW_COUNT) c = 0;
				bigmig_config.chip_slow = (unsigned char)((c + 1) % CHIP_SLOW_COUNT);
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "Slow Chip", ack);
				}
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 6)
			{
				bigmig_config.dbf_slow = bigmig_config.dbf_slow ? 0 : 1;
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "Slow DBF", ack);
				}
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 7)
			{
				unsigned char c = bigmig_config.ccr_scan_idx;
				if (c >= CCR_SCAN_COUNT) c = 0;
				bigmig_config.ccr_scan_idx = (unsigned char)((c + 1) % CCR_SCAN_COUNT);
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "CCRD scan", ack);
				}
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 8)
			{
				bigmig_config.blt_pace = (unsigned char)((bigmig_blt_pace_canon(bigmig_config.blt_pace) + 1)
				                                         % BIGMIG_BLT_PACE_COUNT);
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "Blt Pace", ack);
				}
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 9)
			{
				bigmig_config.inloop_off = (bigmig_config.inloop_off == 1u) ? 0u : 1u;
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "InnerLoop", ack);
				}
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 10)
			{
				const unsigned cur = bigmig_lcnt_eff(bigmig_config.lcnt);
				const unsigned nv  = bigmig_lcnt_next(cur, bigmig_jit_sel_disp());
				bigmig_config.lcnt = bigmig_lcnt_store(nv);
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_JIT1, "LCNT", ack);
				}
				menustate = MENU_BIGMIG_JIT1;
			}
			else if (menusub == 11 && emu68_reset_pending())
			{
				menustate = MENU_NONE1;
				OsdDisable();
				bigmig_reset();
			}
			else if (menusub == 12)
			{
				menustate = MENU_BIGMIG_EMU68A9_1;
#ifdef BIGMIG_DE25
				menusub = 2;
#else
				menusub = 1;
#endif
			}
		}
		if (menu) menustate = MENU_NONE1;
#ifdef BIGMIG_DE25
		else if (back || left) { menustate = MENU_BIGMIG_EMU68A9_1; menusub = 2; }
#else
		else if (back || left) { menustate = MENU_BIGMIG_EMU68A9_1; menusub = 1; }
#endif
		break;

#ifdef BIGMIG_DE25
	case MENU_BIGMIG_3DX2_1:
		helptext_idx = HELPTEXT_BIGMIG_EMU68;
		helptexts[HELPTEXT_BIGMIG_EMU68] = menusub == 0 ? bigmig_helptext_3dgpu
		                                 : menusub == 1 ? bigmig_helptext_3dvsync : bigmig_helptext_3dx2;
		menumask = 0x07;    /* 3D GPU Wait (0), 3D VSync (1), Back (2) */
		OsdSetTitle("3Dx2 GPU");
		parentstate = menustate;
		m = 0;
		OsdWrite(m++, "", 0, 0);
		strcpy(s, " 3D GPU Wait: ");
		{
			char a3v[16];
			bigmig_a3d_wait_value(a3v, sizeof(a3v));
			strcat(s, a3v);
		}
		OsdWrite(m++, s, menusub == 0, 0);
		strcpy(s, " 3D VSync: ");
		{
			char vsv[16];
			bigmig_a3d_vsync_value(vsv, sizeof(vsv));
			strcat(s, vsv);
		}
		OsdWrite(m++, s, menusub == 1, 0);

		for (int i = m; i < OsdGetSize() - 1; i++) OsdWrite(i, "", 0, 0);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 2, 0);
		bigmig_page_note_draw(MENU_BIGMIG_3DX2_1);

		menustate = MENU_BIGMIG_3DX2_2;
		break;

	case MENU_BIGMIG_3DX2_2:
		saved_menustate = MENU_BIGMIG_3DX2_1;
		if (bigmig_page_note_due(MENU_BIGMIG_3DX2_1)) menustate = MENU_BIGMIG_3DX2_1;
		if (select || minus || plus)
		{
			if (menusub == 0)
			{
				bigmig_config.a3d_wait_exact = bigmig_config.a3d_wait_exact ? 0u : 1u;
				bigmig_feats_publish();
				{
					int ack = emu68_live_apply();
					bigmig_live_note(MENU_BIGMIG_3DX2_1, "3D GPU Wait", ack);
				}
				menustate = MENU_BIGMIG_3DX2_1;
			}
			else if (menusub == 1)
			{
				bigmig_config.a3d_flip_vsync = bigmig_config.a3d_flip_vsync ? 0u : 1u;
				bigmig_feats_publish();
				bigmig_page_note(MENU_BIGMIG_3DX2_1, bigmig_config.a3d_flip_vsync ? "3D VSync: ON after Reset"
				                                                                  : "3D VSync: OFF after Reset", BIGMIG_NOTE_MS);
				menustate = MENU_BIGMIG_3DX2_1;
			}
			else if (menusub == 2 && select)
			{
				menustate = MENU_BIGMIG_MAIN1;
				menusub = 9;   /* the 3Dx2 GPU row */
			}
		}
		if (menu) menustate = MENU_NONE1;
		else if (back || left) { menustate = MENU_BIGMIG_MAIN1; menusub = 9; }   /* BigMig-DE25 3dx2: the 3Dx2 GPU row */
		break;
#endif
	case MENU_BIGMIG_CHIPSET1:
		helptext_idx = HELPTEXT_BIGMIG_SYSTEM;
		menumask = 0x7FF;
		if (bigmig_config.rtg_off) menumask &= ~0x10u;
		menumask = ((menumask & ~1u) << 1) | (menumask & 1u) | 2u;
		OsdSetTitle("System");
		parentstate = menustate;

		m = 0;
		OsdWrite(m++, "", 0, 0);
		{
		const uint32_t bmsys_vis = menusub;
		const uint32_t menusub = bmsys_vis == 0 ? 0u : bmsys_vis == 1 ? 99u : bmsys_vis - 1u;
		strcpy(s, " Chipset  : ");
		strcat(s, bigmig_chipset_msg[(bigmig_config.chipset >> 2) & 7]);
		OsdWrite(m++, s, menusub == 0, 0);
		strcpy(s, " Turbo Blitter: ");
		strcat(s, bigmig_turbo_blit_on(bigmig_get_extcfg()) ? "ON (Default)" : "OFF");
		OsdWrite(m++, s, bmsys_vis == 1, 0);
		strcpy(s, " ChipRAM  : ");
		strcat(s, bigmig_memory_chip_msg[bigmig_config.memory & 0x03]);
		OsdWrite(m++, s, menusub == 1, 0);
		strcpy(s, " FastRAM  : ");
		if (bigmig_config.cpu & BIGMIG_CPU_EMU68)
		{
#ifdef BIGMIG_DE25
#else
#endif
#ifdef BIGMIG_DE25
			strcat(s, BIGMIG_FAST_TOTAL_MSG);
#else
			strcat(s, "264M");
#endif
			OsdWrite(m++, s, menusub == 2, 0);
		}
		else
		{
			strcat(s, bigmig_memory_fast_msg[((bigmig_config.memory >> 4) & 0x03) | ((bigmig_config.memory & 0x80) >> 5)]);
			OsdWrite(m++, s, menusub == 2, 0);
		}

		OsdWrite(m++, "", 0, 0);
		strcpy(s, " ZZ9000 RTG    : ");
#ifdef BIGMIG_DE25
		strcat(s, "ON (fixed)");
#else
		strcat(s, bigmig_config.rtg_off ? "OFF" : "ON");
#endif
		OsdWrite(m++, s, menusub == 3, 0);
		strcpy(s, " ZZ9000 Network: ");
		strcat(s, bigmig_config.rtg_off ? "- needs RTG"          /* 11 chars: the row is 29 wide */
		                                 : bigmig_zznet_mode_msg(bigmig_zznet_mode_usable(bigmig_config.zznet_on)));
		OsdWrite(m++, s, menusub == 4, bigmig_config.rtg_off);
		strcpy(s, " BigMig AHI/MHI: ");
		strcat(s, bigmig_config.ahi_off ? "OFF" : "ON");
		OsdWrite(m++, s, menusub == 5, 0);
		strcpy(s, " Emu68 DevTree : ");
		strcat(s, bigmig_config.dtree_on ? "ON" : "OFF");
		OsdWrite(m++, s, menusub == 6, 0);

		OsdWrite(m++, "", 0, 0);
		strcpy(s, " Joystick : ");
		strcat(s, config_joystick_mode[(bigmig_config.autofire & 6) >> 1]);
		OsdWrite(m++, s, menusub == 7, 0);
		strcpy(s, " ROM: ");
		{
			char *path = HomeDir();
			int len = strlen(path);
			char *name = bigmig_config.kickstart;
			if (!strncasecmp(name, path, len))  name += len + 1;
			strncat(&s[3], name, 24);
		}
		OsdWrite(m++, s, menusub == 8, 0);
		strcpy(s, " HRTmon: ");
		strcat(s, (bigmig_config.memory & 0x40) ? "enabled " : "disabled");
		OsdWrite(m++, s, menusub == 9, 0);

		for (int i = m; i < OsdGetSize() - 1; i++) OsdWrite(i, "", 0, 0);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 10, 0);
		}
		bigmig_page_note_draw(MENU_BIGMIG_CHIPSET1);

		menustate = MENU_BIGMIG_CHIPSET2;
		break;

	case MENU_BIGMIG_CHIPSET2:
		saved_menustate = MENU_BIGMIG_CHIPSET1;
		if (bigmig_page_note_due(MENU_BIGMIG_CHIPSET1)) menustate = MENU_BIGMIG_CHIPSET1;
		if ((select || minus || plus) && menusub == 1)
		{
			bigmig_set_extcfg(bigmig_get_extcfg() ^ BIGMIG_EXTCFG_TURBO_BLIT);
			menustate = MENU_BIGMIG_CHIPSET1;
		}
		{
		const uint32_t bmsys_vis = menusub;
		uint32_t menusub = bmsys_vis == 0 ? 0u : bmsys_vis == 1 ? 99u : bmsys_vis - 1u;
		const uint32_t bmsys_in = menusub;

		if (select || minus || plus)
		{
			if (menusub == 0)
			{
				if (minus)
				{
					switch (bigmig_config.chipset & 0x1c)
					{
					case BIGMIG_CHIPSET_A1000:
						bigmig_config.chipset = (bigmig_config.chipset & 3) | BIGMIG_CHIPSET_AGA | BIGMIG_CHIPSET_ECS;
						break;
					case (BIGMIG_CHIPSET_AGA | BIGMIG_CHIPSET_ECS):
						bigmig_config.chipset = (bigmig_config.chipset & 3) | BIGMIG_CHIPSET_ECS;
						break;
					case BIGMIG_CHIPSET_ECS:
						bigmig_config.chipset = (bigmig_config.chipset & 3) | 0;
						break;
					case 0:
						bigmig_config.chipset = (bigmig_config.chipset & 3) | BIGMIG_CHIPSET_A1000;
						break;
					}
				}
				else
				{
					switch (bigmig_config.chipset & 0x1c)
					{
					case BIGMIG_CHIPSET_A1000:
						bigmig_config.chipset = (bigmig_config.chipset & 3) | 0;
						break;
					case 0:
						bigmig_config.chipset = (bigmig_config.chipset & 3) | BIGMIG_CHIPSET_ECS;
						break;
					case BIGMIG_CHIPSET_ECS:
						bigmig_config.chipset = (bigmig_config.chipset & 3) | BIGMIG_CHIPSET_AGA | BIGMIG_CHIPSET_ECS;
						break;
					case (BIGMIG_CHIPSET_AGA | BIGMIG_CHIPSET_ECS):
						bigmig_config.chipset = (bigmig_config.chipset & 3) | BIGMIG_CHIPSET_A1000;
						break;
					}
				}

				menustate = MENU_BIGMIG_CHIPSET1;
				bigmig_ConfigChipset();
			}
			else if (menusub == 1 || menusub == 2)
			{
				menustate = MENU_BIGMIG_CHIPSET1;
			}
			else if (menusub == 7)
			{
				uint8_t x = (bigmig_config.autofire & 6) >> 1;
				if (minus)
				{
					x = (x - 1) & 3;
					if (x == 3) x = 2;
				}
				else
				{
					x = (x + 1) & 3;
					if (x == 3) x = 0;
				}

				bigmig_config.autofire = (bigmig_config.autofire & ~6) | (x << 1);
				menustate = MENU_BIGMIG_CHIPSET1;
				bigmig_ConfigAutofire(bigmig_config.autofire, 6);
			}
			else if (menusub == 8 && select)
			{
				ioctl_index = 1;
				SelectFile(Selected_F[4], "ROM", SCANO_DIR, MENU_BIGMIG_ROMFILE_SELECTED, MENU_BIGMIG_CHIPSET1);
			}
			else if (menusub == 9)
			{
				bigmig_config.memory ^= 0x40;
				menustate = MENU_BIGMIG_CHIPSET1;
			}
			else if (menusub == 6)
			{
				bigmig_config.dtree_on = bigmig_config.dtree_on ? 0u : 1u;
				bigmig_feats_publish();
#ifdef BIGMIG_DE25
				bigmig_page_note(MENU_BIGMIG_CHIPSET1, bigmig_config.dtree_on ? "DevTree ON after Reset"
				                                                              : "DevTree OFF after Reset", 2500);
#else
				Info(bigmig_config.dtree_on ? "Emu68 DevTree ON after Reset" : "Emu68 DevTree OFF after Reset", 2500);
#endif
				menustate = MENU_BIGMIG_CHIPSET1;
			}
			else if (menusub == 4)
			{
				bigmig_zznet_set_mode(bigmig_zznet_mode_next(bigmig_zznet_mode_usable(bigmig_config.zznet_on), minus));
				bigmig_page_note(MENU_BIGMIG_CHIPSET1,
				                 bigmig_config.zznet_on == BIGMIG_ZZNET_ETH0    ? "Ethernet eth0 (live)"    :
				                 bigmig_config.zznet_on == BIGMIG_ZZNET_ETH1    ? "Ethernet eth1 (live)"    :
				                 bigmig_config.zznet_on == BIGMIG_ZZNET_MACVLAN ? "Ethernet macvlan (live)" :
				                 bigmig_config.zznet_on == BIGMIG_ZZNET_TAP     ? "Ethernet tap0 (live)"    :
				                                                                  "Ethernet OFF (live)", 2500);
				menustate = MENU_BIGMIG_CHIPSET1;
			}
			else if (menusub == 3 || menusub == 5)
			{
#ifdef BIGMIG_DE25
				if (menusub == 3)
					bigmig_page_note(MENU_BIGMIG_CHIPSET1, "ZZ9000 RTG: always on (DE25)", 2500);
				else
				{
					bigmig_config.ahi_off = !bigmig_config.ahi_off;
					bigmig_feats_publish();
					bigmig_page_note(MENU_BIGMIG_CHIPSET1, bigmig_config.ahi_off ? "AHI/MHI OFF after Reset"
					                                                             : "AHI/MHI ON after Reset", 2500);
				}
#else
				if (menusub == 3) {
					bigmig_config.rtg_off = !bigmig_config.rtg_off;
					if (bigmig_config.rtg_off) {
						if (bigmig_config.zznet_on) {
							bigmig_config.zznet_on = 0;
							bigmig_zznet_stop();
						}
						if (menusub == 4) menusub = 3;
					}
				}
				else              bigmig_config.ahi_off = !bigmig_config.ahi_off;
				bigmig_feats_publish();
				Info(menusub == 3 ? (bigmig_config.rtg_off ? "ZZ9000 RTG OFF after the next Reset"
				                                            : "ZZ9000 RTG ON after the next Reset")
				                  : (bigmig_config.ahi_off ? "BigMig AHI/MHI OFF after the next Reset"
				                                            : "BigMig AHI/MHI ON after the next Reset"), 2500);
#endif
				menustate = MENU_BIGMIG_CHIPSET1;
			}
			else if (menusub == 10)
			{
				menustate = MENU_BIGMIG_MAIN1;
#ifdef BIGMIG_DE25
				menusub = 11;
#else
				menusub = 10;
#endif
			}
		}
		if (menusub != bmsys_in || menustate == MENU_BIGMIG_MAIN1) ::menusub = menusub;
		}

		if (menu)
		{
			menustate = MENU_NONE1;
		}
		else if (back || left)
		{
			menustate = MENU_BIGMIG_MAIN1;
#ifdef BIGMIG_DE25
			menusub = 11;
#else
			menusub = 10;
#endif
		}
		break;

	case MENU_BIGMIG_ROMFILE_SELECTED:
		memcpy(Selected_F[4], selPath, sizeof(Selected_F[4]));
		bigmig_set_kickstart(selPath);
		menustate = MENU_BIGMIG_CHIPSET1;
		break;

	case MENU_BIGMIG_EXTROMFILE_SELECTED:
		memcpy(Selected_F[5], selPath, sizeof(Selected_F[5]));
		bigmig_set_extrom(selPath);
		menustate = MENU_BIGMIG_CHIPSET1;
		break;

	case MENU_BIGMIG_DISK1:
		if (bigmighd_reject_slot >= 0)
		{
			bigmighd_reject_slot = -1;
			Info(bigmighd_reject_msg, 3000);
		}
		helptext_idx = HELPTEXT_BIGMIG_DRIVES;
		OsdSetTitle("Drives");

		m = 0;
		parentstate = menustate;
		menumask = 0x61;
		if (bigmig_config.ide_cfg & 1) menumask |= 0x1E;
		OsdWrite(m++, "", 0, 0);
		strcpy(s, " BigMig HDs Board  : ");
		strcat(s, (bigmig_config.ide_cfg & 1) ? BM_OSD_VAL("On ", "ON ") : BM_OSD_VAL("Off", "OFF"));
		OsdWrite(m++, s, menusub == 0, 0);
		OsdWrite(m++);

		for (uint i = 0; i < 4; i++)
		{
			sprintf(s, " Disk %u: ", i);
			if (bigmig_config.hardfile[i].filename[0])
			{
				char *name = bigmig_config.hardfile[i].filename;
				char *p = strrchr(name, '/');
				if (p) name = p + 1;
				strncat(s, name, 23);
			}
			else strcat(s, "* no disk *");
			OsdWrite(m++, s, (bigmig_config.ide_cfg & 1) ? (menusub == i + 1) : 0, !(bigmig_config.ide_cfg & 1));
		}

		OsdWrite(m++);
		sprintf(s, " Floppy Disk Turbo : %s", bigmig_config.floppy.speed ? BM_OSD_VAL("On", "ON") : BM_OSD_VAL("Off", "OFF"));
		OsdWrite(m++, s, menusub == 5, 0);
		OsdWrite(m++);
		OsdWrite(m++, " Disk changes apply on reset", 0, 1);

		for (; m < OsdGetSize() - 1; m++) OsdWrite(m);

		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 6, 0);
		menustate = MENU_BIGMIG_DISK2;
		break;

	case MENU_BIGMIG_DISK2:
		saved_menustate = MENU_BIGMIG_DISK1;

		if (select || recent || minus || plus)
		{
			if (menusub == 0)
			{
				if (select)
				{
					bigmig_config.ide_cfg ^= 1;
					menustate = MENU_BIGMIG_DISK1;
				}
			}
			else if (menusub >= 1 && menusub <= 4)
			{
				int idx = menusub - 1;
				if (bigmig_config.hardfile[idx].filename[0])
				{
					int was_cd = bigmig_is_cd_image(bigmig_config.hardfile[idx].filename);
					bigmig_config.hardfile[idx].filename[0] = 0;
					bigmig_config.hardfile[idx].cfg = 0;
					Selected_S[idx][0] = 0;
					if (was_cd) bigmighd_request_open(idx, "");
					menustate = MENU_BIGMIG_DISK1;
				}
				else if (select || recent)
				{
					fs_Options = SCANO_DIR | SCANO_UMOUNT;
					fs_MenuSelect = MENU_BIGMIG_HDFFILE_SELECTED;
					fs_MenuCancel = MENU_BIGMIG_DISK1;
					strcpy(fs_pFileExt, "HDFVHDIMGDSKISOCUECHD");
					if (select) SelectFile(Selected_S[idx], fs_pFileExt, fs_Options, fs_MenuSelect, fs_MenuCancel);
					else if (recent_init(500)) menustate = MENU_RECENT1;
				}
			}
			else if (menusub == 5 && select)
			{
				bigmig_config.floppy.speed ^= 1;
				bigmig_ConfigFloppy(bigmig_config.floppy.drives, bigmig_config.floppy.speed);
				menustate = MENU_BIGMIG_DISK1;
			}
			else if (menusub == 6 && select) // return to previous menu
			{
				menustate = MENU_BIGMIG_MAIN1;
				menusub = 7;
			}
		}

		if (menu)
		{
			menustate = MENU_NONE1;
		}
		else if (back || left)
		{
			menustate = MENU_BIGMIG_MAIN1;
			menusub = 7;
		}
		break;

	case MENU_BIGMIG_HDFFILE_SELECTED:
		{
			int num = menusub - 1;
			if (num < 0 || num > 3) { menustate = MENU_BIGMIG_DISK1; break; }

			int slot_had_disk = bigmig_config.hardfile[num].filename[0] &&
			                    !bigmig_is_cd_image(bigmig_config.hardfile[num].filename);

			memcpy(Selected_S[num], selPath, sizeof(Selected_S[num]));
			recent_update(SelectedDir, selPath, SelectedLabel, 500);
			uint len = strlen(selPath);
			if (len > sizeof(bigmig_config.hardfile[num].filename) - 1) len = sizeof(bigmig_config.hardfile[num].filename) - 1;
			if(len) memcpy(bigmig_config.hardfile[num].filename, selPath, len);
			bigmig_config.hardfile[num].filename[len] = 0;

			{
				int is_cd = bigmig_is_cd_image(bigmig_config.hardfile[num].filename);
				bigmig_config.hardfile[num].cfg = len ? (is_cd ? 2 : 1) : 0;

				if (is_cd && !slot_had_disk)
					bigmighd_request_open(num, bigmig_config.hardfile[num].filename);
				else if (ide_is_placeholder(num))
					bigmighd_request_open(num, bigmig_config.hardfile[num].filename);
			}

			menustate = MENU_BIGMIG_DISK1;
		}
		break;

	case MENU_BIGMIG_VIDEO1:
		menumask = 0x1ffd;
		parentstate = menustate;
		helptext_idx = 0; // helptexts[HELPTEXT_VIDEO];

		m = 0;
		OsdSetTitle("Audio & Video");

		strcpy(s, " TV Standard   : ");
		strcat(s, bigmig_config.chipset & BIGMIG_CHIPSET_NTSC ? "NTSC" : "PAL");
		OsdWrite(m++, s, menusub == 0, 0);
#ifdef BIGMIG_DE25
		/* DE25 (Ruben Aparicio (@raparici)): the "Zero Lag" row at index 1 (strings: de25/de25_zerolag.h).  Greyed
		   for "n/a" (a core without Genlock) and "n/a (DV)" (upstream forces vsync_adjust 0 and no VRR there); the
		   ini's "Genlock (ini)" / "VRR (ini)" are locked but drawn normal, like the System page's FastRAM row (the
		   OSD never overrides the ini).  The DE10 keeps the gap. */
		{
			int zl_grey = 0;
			const char *zl_txt = video_zerolag_row_text(&zl_grey, NULL);   /* the ini rows are not greyed */
			strcpy(s, DE25_ZL_ROW_LABEL);
			strcat(s, zl_txt);
			OsdWrite(m++, s, menusub == 1, zl_grey);
			menumask |= 0x2u;
		}
#else
		OsdWrite(m++, "", 0, 0);
#endif
#ifdef BIGMIG_DE25
		/* The Zero Lag row only selects; while the selection differs from the value in
		   effect, " Apply" takes index 2 here and "Video area by" is hidden (same index: menumask, the cursor walk and
		   every back-link stay as they are).  Apply opens the Zero Lag page (WARNING, Back by default). */
		if (de25_zl_apply_shown())
		{
			OsdWrite(m++, DE25_ZL_APPLY_ROW, menusub == 2, 0);
		}
		else
		{
			strcpy(s, " Video area by : ");
			strcat(s, config_blank_msg[(bigmig_config.scanlines >> 6) & 3]);
			OsdWrite(m++, s, menusub == 2, 0);
		}
#else
		strcpy(s, " Video area by : ");
		strcat(s, config_blank_msg[(bigmig_config.scanlines >> 6) & 3]);
		OsdWrite(m++, s, menusub == 2, 0);
#endif
		strcpy(s, " Aspect Ratio  : ");
		bigmig_config.scanlines = (get_ar_name((bigmig_config.scanlines >> 4) & 3, s) << 4) | (bigmig_config.scanlines & ~0x30);
		OsdWrite(m++, s, menusub == 3, 0);
		strcpy(s, " Pixel Clock   : ");
		strcat(s, (bigmig_get_extcfg() & 0x400) ? "Adaptive" : "28MHz");
		OsdWrite(m++, s, menusub == 4, 0);
		strcpy(s, " Scaling       : ");
		strcat(s,config_scale[(bigmig_get_extcfg() >> 11) & 7]);
		OsdWrite(m++, s, menusub == 5, 0);
		strcpy(s, " RTG Upscaling : ");
		strcat(s, (bigmig_get_extcfg() & 0x4000) ? "HV-Integer" : "Normal");
		OsdWrite(m++, s, menusub == 6, 0);

		OsdWrite(m++);
		strcpy(s, " Stereo mix    : ");
		strcat(s, config_stereo_msg[bigmig_config.audio & 3]);
		OsdWrite(m++, s, menusub == 7, 0);
		strcpy(s, " Audio Filter  : ");
		strcat(s, (~bigmig_get_extcfg() & 0x10000) ? "Auto(LED)" : (bigmig_get_extcfg() & 0x8000) ? BM_OSD_VAL("On", "ON") : BM_OSD_VAL("Off", "OFF"));
		OsdWrite(m++, s, menusub == 8, 0);
		strcpy(s, " Model         : ");
		strcat(s, (bigmig_get_extcfg() & 0x20000) ? "A4000" : "A2000");
		OsdWrite(m++, s, menusub == 9, 0);
		strcpy(s, " Paula Output  : ");
		strcat(s, (bigmig_get_extcfg() & 0x40000) ? "PWM" : "Normal");
		OsdWrite(m++, s, menusub == 10, 0);

		OsdWrite(m++);
		OsdWrite(m++, bigmig_get_adjust() ? " Finish screen adjustment" : " Adjust screen position", menusub == 11, 0);
		for (; m < OsdGetSize() - 1; m++) OsdWrite(m);
		OsdWrite(OsdGetSize() - 1, STD_BACK, menusub == 12, 0);

		menustate = MENU_BIGMIG_VIDEO2;
		break;

	case MENU_BIGMIG_VIDEO2:
		saved_menustate = MENU_BIGMIG_VIDEO1;
		if (select || minus || plus)
		{
			menustate = MENU_BIGMIG_VIDEO1;
			switch(menusub)
			{
			case 0:
				bigmig_config.chipset ^= BIGMIG_CHIPSET_NTSC;
				bigmig_ConfigChipset();
				break;


#ifdef BIGMIG_DE25
			case 1:   /* Zero Lag: it only selects (the " Apply" row below appears when it differs) */
				{
					int zl_locked = 0;
					video_zerolag_row_text(NULL, &zl_locked);
					if (zl_locked) break;   /* Direct Video, a core without Genlock (n/a), or the ini decides (locked, drawn normal) */
					de25_zl_row_cycle(minus);   /* OFF <-> Genlock; nothing switches */
				}
				break;
#endif

			case 2:
#ifdef BIGMIG_DE25
				if (de25_zl_apply_shown())   /* " Apply" holds index 2 (Video area by hidden) */
				{
					if (select && de25_zl_apply() == DE25_ZL_R_PAGE) bigmig_zerolag_open(1);
					break;
				}
#endif
				bigmig_config.scanlines &= ~0x80;
				bigmig_config.scanlines ^= 0x40;
				bigmig_ConfigVideo(bigmig_config.scanlines);
				break;

			case 3:
				bigmig_config.scanlines = (next_ar((bigmig_config.scanlines >> 4) & 3, minus) << 4) | (bigmig_config.scanlines & ~0x30);
				bigmig_ConfigVideo(bigmig_config.scanlines);
				break;

			case 4:
				bigmig_set_extcfg(bigmig_get_extcfg() ^ 0x400);
				break;

			case 5:
				{
					int mode = (bigmig_get_extcfg() >> 11) & 7;
					if (minus) mode = (mode <= 0) ? 4 : (mode - 1);
					else mode = (mode >= 4) ? 0 : (mode + 1);
					bigmig_set_extcfg((bigmig_get_extcfg() & ~0x3800) | (mode << 11));
				}
				break;

			case 6:
				bigmig_set_extcfg(bigmig_get_extcfg() ^ 0x4000);
				break;

			case 7:
				bigmig_config.audio = (bigmig_config.audio + (minus ? -1 : 1)) & 3;
				bigmig_ConfigAudio(bigmig_config.audio);
				break;

			case 8:
				{
					int mode = (bigmig_get_extcfg() >> 15) & 3;
					if (minus) mode = (mode == 2) ? 0 : (mode - 1);
					else mode = (mode == 0) ? 2 : (mode + 1);
					bigmig_set_extcfg((bigmig_get_extcfg() & ~0x18000) | ((mode & 3) << 15));
				}
				break;

			case 9:
				bigmig_set_extcfg(bigmig_get_extcfg() ^ 0x20000);
				break;

			case 10:
				bigmig_set_extcfg(bigmig_get_extcfg() ^ 0x40000);
				break;

			case 11:
				if (select)
				{
					menustate = MENU_NONE1;
					bigmig_set_adjust(bigmig_get_adjust() ? 0 : 1);
				}
				break;

			case 12:
				if (select)
				{
					menustate = MENU_BIGMIG_MAIN1;
#ifdef BIGMIG_DE25
					de25_zl_row_reset();   /* an unapplied pick is dropped when the page is left */
					menusub = 12;
#else
					menusub = 11;
#endif
				}
				break;
			}
		}
		else if (menu)
		{
			menustate = MENU_NONE1;
		}
		else if (back || left)
		{
			menustate = MENU_BIGMIG_MAIN1;
#ifdef BIGMIG_DE25
			de25_zl_row_reset();   /* an unapplied pick is dropped when the page is left */
			menusub = 12;
#else
			menusub = 11;
#endif
		}
		break;

#ifdef BIGMIG_DE25
	/* The Zero Lag page: opened by the Audio & Video " Apply" row (the WARNING
	   step: Back / Apply, the cursor on Back) or taken by bigmig_zerolag_hook() (bigmig_menu_glue.inc) when a boot
	   probation counts; after Apply it is the PROBATION step (Cancel / Keep, the cursor on Cancel).  The keys are read
	   HERE from the raw code: up / down move, Enter takes the item under the cursor (not within DE25_ZL_GUARD_MS of the
	   step opening), any other PRESS is Back / Cancel.  Every string is in de25/de25_zerolag.h. */
	case MENU_BIGMIG_ZEROLAG1:
		{
			char zl_line[48];
			const int prob = de25_zl_probation();
			if (zl_page_fresh)
			{
				zl_page_fresh = 0;
				de25_zl_page_shown();   /* the boot's PROBATION page: cursor on Cancel; no-op for the WARNING step */
			}
			const int pg  = de25_zl_page();
			const int cur = de25_zl_cursor();
			parentstate  = menustate;
			menumask     = 0;           /* the cursor is the module's (de25_zl_cursor()), not menu.cpp's walk */
			helptext_idx = 0;
			OsdSetTitle(DE25_ZL_NAME);
			m = 0;
			OsdWrite(m++);
			if (pg == DE25_ZL_PG_WARN)
			{
				snprintf(zl_line, sizeof(zl_line), DE25_ZL_WARN1_FMT, de25_zl_value_name(de25_zl_selected()));
				OsdWrite(m++, zl_line, 0, 0);
				OsdWrite(m++, DE25_ZL_WARN2, 0, 0);
				OsdWrite(m++, DE25_ZL_WARN3, 0, 0);
				snprintf(zl_line, sizeof(zl_line), DE25_ZL_WARN4_FMT, DE25_ZL_PROBATION_MS / 1000);
				OsdWrite(m++, zl_line, 0, 0);
				OsdWrite(m++);
				OsdWrite(m++, DE25_ZL_ITEM_BACK, cur == 0, 0);
				OsdWrite(m++, DE25_ZL_ITEM_APPLY, cur == 1, 0);
			}
			else
			{
				snprintf(zl_line, sizeof(zl_line), DE25_ZL_TRY_FMT, de25_zl_value_name(de25_zl_value()));
				OsdWrite(m++, zl_line, 0, 0);
				OsdWrite(m++);
				if (prob == DE25_ZL_P_COUNTING)
				{
					snprintf(zl_line, sizeof(zl_line), DE25_ZL_TRY_COUNT_FMT, de25_zl_value_name(de25_zl_prev()),
					         de25_zl_seconds_left());
					OsdWrite(m++, zl_line, 0, 0);
				}
				else
				{
					OsdWrite(m++, video_zerolag_rtg() ? DE25_ZL_ASK_PAUSED : DE25_ZL_ASK_WAIT, 0, 0);
				}
				OsdWrite(m++, DE25_ZL_TRY_OTHER, 0, 0);
				OsdWrite(m++);
				OsdWrite(m++, DE25_ZL_ITEM_CANCEL, cur == 0, 0);
				OsdWrite(m++, DE25_ZL_ITEM_KEEP, cur == 1, 0);
			}
			for (; m < OsdGetSize(); m++) OsdWrite(m);
			zl_drawn_secs = de25_zl_seconds_left();
			zl_drawn_prob = prob;
			zl_drawn_page = pg;
			menustate = MENU_BIGMIG_ZEROLAG2;
		}
		break;

	case MENU_BIGMIG_ZEROLAG2:
		if (de25_zl_page() == DE25_ZL_PG_NONE)
		{
			/* answered elsewhere (the timeout in the hook): the previous value is in effect again */
			bigmig_zerolag_answer(DE25_ZL_R_CANCELLED);
		}
		else if (c && !(c & UPSTROKE))
		{
			/* a PRESS (releases never answer: the Enter that pressed Apply comes back here as its release) */
			const int k = (c == KEY_UP) ? DE25_ZL_K_UP : (c == KEY_DOWN) ? DE25_ZL_K_DOWN :
			              (c == KEY_ENTER || c == KEY_KPENTER) ? DE25_ZL_K_ENTER : DE25_ZL_K_OTHER;
			const int r = de25_zl_page_key(k);
			if (r == DE25_ZL_R_MOVED || r == DE25_ZL_R_SWITCHED) menustate = MENU_BIGMIG_ZEROLAG1;
			else if (r != DE25_ZL_R_NONE) bigmig_zerolag_answer(r);
		}
		else if (menu || back)
		{
			bigmig_zerolag_answer(de25_zl_page_key(DE25_ZL_K_OTHER));   /* a mapped hold (OSD / back): Back / Cancel */
		}
		else if (de25_zl_tick())
		{
			bigmig_zerolag_answer(DE25_ZL_R_CANCELLED);
		}
		else if (de25_zl_seconds_left() != zl_drawn_secs || de25_zl_probation() != zl_drawn_prob ||
		         de25_zl_page() != zl_drawn_page)
		{
			menustate = MENU_BIGMIG_ZEROLAG1;   /* the countdown, or paused <-> counting */
		}
		if (menustate == MENU_BIGMIG_ZEROLAG3 && zl_answer != DE25_ZL_R_BACK)
		{
			char zl_line[48];
			if (zl_answer == DE25_ZL_R_KEPT) snprintf(zl_line, sizeof(zl_line), " " DE25_ZL_DONE_KEPT_FMT, de25_zl_value_name(de25_zl_value()));
			else snprintf(zl_line, sizeof(zl_line), " " DE25_ZL_DONE_BACK_FMT, de25_zl_value_name(de25_zl_value()));
			for (m = 0; m < OsdGetSize(); m++) OsdWrite(m, m == 3 ? zl_line : "", 0, 0);
		}
		break;

	case MENU_BIGMIG_ZEROLAG3:
		if ((c & UPSTROKE) || CheckTimer(zl_answer_timer)) bigmig_zerolag_close();
		break;
#endif

		/******************************************************************/
		/* system menu */


	case MENU_BIGMIG_MT32PI_1:
		{
			parentstate = menustate;
			OsdSetTitle("MT32-pi");
			menumask = 0x7F;
			uint32_t mt32_cfg = bigmig_get_extcfg();

			m = 0;
			OsdWrite(m++);
			strcpy(s, " Use MT32-pi:            ");
			strcat(s, (mt32_cfg & 0x2) ? " No" : "Yes");
			OsdWrite(m++, s, menusub == 0);

			strcpy(s, " Show Info: ");
			switch ((mt32_cfg >> 8) & 3)
			{
			case 0:
				strcat(s, "              No");
				break;

			case 1:
				strcat(s, "             Yes");
				break;

			case 2:
				strcat(s, BM_OSD_VAL("  LCD-On(non-FB)", "  LCD-ON(non-FB)"));
				break;

			case 3:
				strcat(s, "LCD-Auto(non-FB)");
				break;
			}
			OsdWrite(m++, s, menusub == 1);

			OsdWrite(m++);
			OsdWrite(m++, " Default Config:");

			strcpy(s, " Synth:           ");
			strcat(s, (mt32_cfg & 0x4) ? "FluidSynth" : "      Munt");
			OsdWrite(m++, s, menusub == 2);

			strcpy(s, " Munt ROM:          ");
			switch ((mt32_cfg >> 3) & 3)
			{
			case 0:
				strcat(s, "MT-32 v1");
				break;

			case 1:
				strcat(s, "MT-32 v2");
				break;

			case 2:
				strcat(s, "  CM-32L");
				break;

			case 3:
				strcat(s, " Unknown");
				break;
			}
			OsdWrite(m++, s, menusub == 3);

			sprintf(s, " SoundFont:                %d", (mt32_cfg >> 5) & 7);
			OsdWrite(m++, s, menusub == 4);

			OsdWrite(m++);
			strcpy(s, " Current Config: ");
			hdmask = spi_uio_cmd16(UIO_GET_OSDMASK, 0);
			if (((hdmask >> 1) & 3) == 1)
			{
				switch ((hdmask >> 3) & 3)
				{
				case 0:
					strcat(s, "   MT-32 v1");
					break;

				case 1:
					strcat(s, "   MT-32 v2");
					break;

				case 2:
					strcat(s, "     CM-32L");
					break;

				default:
					strcat(s, "    Unknown");
					break;
				}
			}
			else if (((hdmask >> 1) & 3) == 2)
			{
				sprintf(s + strlen(s), "SoundFont %d", (hdmask >> 3) & 7);
			}
			else
			{
				strcat(s, "    Unknown");
			}
			OsdWrite(m++, s);

			OsdWrite(m++);
			OsdWrite(m++, " Reset Hanging Notes", menusub == 5);

			while (m < 15) OsdWrite(m++);
			OsdWrite(15, STD_BACK, menusub == 6, 0);

			menustate = MENU_BIGMIG_MT32PI_2;
		}
		break;


	case MENU_BIGMIG_MT32PI_2:
		if (menu || back || left || (select && menusub == 6))
		{
			menustate = MENU_BIGMIG_MAIN1;
#ifdef BIGMIG_DE25
			menusub = 13;
#else
			menusub = 12;
#endif
		}
		else if (select || plus || minus)
		{
			uint32_t mt32_cfg = bigmig_get_extcfg();

			switch (menusub)
			{
			case 0:
				mt32_cfg ^= 0x2;
				menustate = MENU_BIGMIG_MT32PI_1;
				break;

			case 1:
				m = (mt32_cfg >> 8) & 3;
				m = (m + (minus ? -1 : 1)) & 3;
				mt32_cfg = (mt32_cfg & ~0x300) | (m<<8);
				menustate = MENU_BIGMIG_MT32PI_1;
				break;

			case 2:
				mt32_cfg ^= 0x4;
				menustate = MENU_BIGMIG_MT32PI_1;
				break;

			case 3:
				m = (mt32_cfg >> 3) & 3;
				if (minus)
				{
					m = (m - 1) & 3;
					if (m == 3) m = 2;
				}
				else
				{
					m = (m + 1) & 3;
					if (m == 3) m = 0;
				}
				mt32_cfg = (mt32_cfg & ~0x18) | (m << 3);
				menustate = MENU_BIGMIG_MT32PI_1;
				break;

			case 4:
				m = (mt32_cfg >> 5) & 7;
				m = (m + (minus ? -1 : 1)) & 7;
				mt32_cfg = (mt32_cfg & ~0xE0) | (m << 5);
				menustate = MENU_BIGMIG_MT32PI_1;
				break;

			case 5:
				if (select)
				{
					bigmig_set_extcfg(mt32_cfg | 1);
					mt32_cfg &= ~1;
					menustate = MENU_BIGMIG_MT32PI_1;
				}
				break;
			}

			bigmig_set_extcfg(mt32_cfg);
		}
		else if (spi_uio_cmd16(UIO_GET_OSDMASK, 0) != hdmask)
		{
			menustate = MENU_BIGMIG_MT32PI_1;
		}
		break;

		/******************************************************************/
		/******************************************************************/

	case MENU_BIGMIG_UPDATE_START:
		menumask = 0;
		parentstate = menustate;
		helptext_idx = 0;
		OsdSetTitle("Check Updates", 0);
		m = 0;
		while (m < 6) OsdWrite(m++);
		OsdWrite(m++, "   Checking for updates...");     /* 26 */
		while (m < OsdGetSize()) OsdWrite(m++);
		OsdUpdate();

		update_timer = GetTimer(BIGMIG_UPDATE_TIMEOUT_MS);
		bigmig_update_auto_seen();
		if (!bigmig_update_start_check())
		{
			menustate = MENU_BIGMIG_UPDATE_RESULT;
			menusub = 0;
			break;
		}
		menustate = MENU_BIGMIG_UPDATE_WAIT;
		break;

	case MENU_BIGMIG_UPDATE_WAIT:
		if (menu)
		{
			/* the user walked away: kill the child rather than leave it holding the card */
			bigmig_update_abandon();
			menustate = MENU_BIGMIG_MAIN1;
			menusub = 16;
			break;
		}
		if (bigmig_update_poll())
		{
			menustate = MENU_BIGMIG_UPDATE_RESULT;
			menusub = 0;
			break;
		}
		if (CheckTimer(update_timer))
		{
			bigmig_update_abandon();
			bigmig_update_set_error("timed out");
			menustate = MENU_BIGMIG_UPDATE_RESULT;
			menusub = 0;
		}
		break;

	case MENU_BIGMIG_UPDATE_RESULT:
		{
			const struct bigmig_update_info *u = bigmig_update_get();
			char wr[BIGMIG_UPDATE_WRAP_ROWS][BIGMIG_UPDATE_WRAP_COLS + 1];
			char msg[sizeof(u->reason) + 2 * sizeof(u->latest) + 32];
			char msg2[sizeof(u->installed) + 16] = "";
			int  nr, i;
			parentstate = menustate;
			helptext_idx = 0;
			OsdSetTitle("Check Updates", 0);
			m = 0;
			while (m < 3) OsdWrite(m++);

#ifndef BIGMIG_DE25
			if (update_d_done)
			{
				menumask = 0x01;
				nr = bigmig_update_wrap(update_d_done_text, 28, wr, BIGMIG_UPDATE_WRAP_ROWS);
				for (i = 0; i < nr; i++)
				{
					snprintf(s, sizeof(s), " %.28s", wr[i]);
					OsdWrite(m++, s);
				}
				OsdWrite(m++);
				OsdWrite(m++, "              OK", menusub == 0);
			}
			else
#endif
			if (u->status == BIGMIG_UPD_CURRENT)
			{
				/* one row, one dismiss.  His wording, and it fits: 27 of 29. */
				menumask = 0x01;
				OsdWrite(m++, " You are already up to date");
				OsdWrite(m++);
				snprintf(msg, sizeof(msg), "%s on %s", u->installed, u->channel);
				nr = bigmig_update_wrap(msg, 26, wr, 2);
				for (i = 0; i < nr; i++)
				{
					snprintf(s, sizeof(s), "   %.26s", wr[i]);
					OsdWrite(m++, s);
				}
				OsdWrite(m++);
				OsdWrite(m++, "              OK", menusub == 0);
			}
#ifndef BIGMIG_DE25
			else if (u->map_ask)
			{
				menumask = 0x1F;   /* five rows, Cancel + a / b / c / d */
				m = 1;
				if (u->status == BIGMIG_UPD_REPAIR)
					OsdWrite(m++, " Installed files changed");   /* 24 */
				else
					OsdWrite(m++, " Updates are available.");    /* 23 */
				snprintf(msg, sizeof(msg), "%s  (from %s)", u->latest, u->installed);
				nr = bigmig_update_wrap(msg, 26, wr, 2);
				for (i = 0; i < nr; i++)
				{
					snprintf(s, sizeof(s), "   %.26s", wr[i]);
					OsdWrite(m++, s);
				}
				OsdWrite(m++);
				OsdWrite(m++, " STOP: this update changes");    /* 26   wording */
				OsdWrite(m++, " the memory map. An old Share"); /* 29 */
				OsdWrite(m++, " handler conflicts with it:");   /* 27 */
				OsdWrite(m++, " install the NEW guest disk");   /* 27 */
				OsdWrite(m++, " first (its Install). Pick:");   /* 27 */
				OsdWrite(m++);
				OsdWrite(m++, "  Cancel",                      menusub == 0);   /*  8 */
				OsdWrite(m++, "  a) Share handler updated",    menusub == 1);   /* 26 */
				OsdWrite(m++, "  b) Guest disk Install done",  menusub == 2);   /* 28 */
				OsdWrite(m++, "  c) I do not use the Share",   menusub == 3);   /* 27 */
				OsdWrite(m++, "  d) Get only the guest disk",  menusub == 4);   /* 28  fetches the HDF, nothing else */
			}
#endif
			else if (u->status == BIGMIG_UPD_AVAILABLE || u->status == BIGMIG_UPD_REPAIR)
			{
				menumask = 0x03;
				if (u->status == BIGMIG_UPD_REPAIR)
				{
					OsdWrite(m++, " Installed files changed");   /* 24 */
					OsdWrite(m++);
					OsdWrite(m++, " Reinstall the set?");        /* 19 */
				}
				else
				{
					OsdWrite(m++, " Updates are available.");    /* 23 */
					OsdWrite(m++);
					if (u->changes && !(u->changes & BIGMIG_UPD_CHANGE_SET))
					{
						if ((u->changes & BIGMIG_UPD_CHANGE_TXT) && (u->changes & BIGMIG_UPD_CHANGE_GUEST))
							OsdWrite(m++, "   A new .txt and guest disk");   /* 28 */
						else if (u->changes & BIGMIG_UPD_CHANGE_TXT)
							OsdWrite(m++, "   A new BigMig .txt");           /* 20 */
						else
							OsdWrite(m++, "   A new guest disk (HDF)");      /* 25 */
						snprintf(msg, sizeof(msg), "(release %s)", u->latest);
					}
					else
					{
						snprintf(msg, sizeof(msg), "%s  (from %s)", u->latest, u->installed);
						if (strlen(msg) > 26)
						{
							snprintf(msg, sizeof(msg), "%s", u->latest);
							snprintf(msg2, sizeof(msg2), "(from %s)", u->installed);
						}
					}
					nr = bigmig_update_wrap(msg, 26, wr, 2);
					for (i = 0; i < nr; i++)
					{
						snprintf(s, sizeof(s), "   %.26s", wr[i]);
						OsdWrite(m++, s);
					}
					nr = bigmig_update_wrap(msg2, 26, wr, 2);        /* 0 rows when empty */
					for (i = 0; i < nr; i++)
					{
						snprintf(s, sizeof(s), "   %.26s", wr[i]);
						OsdWrite(m++, s);
					}
					OsdWrite(m++);
					OsdWrite(m++, " Download them now?");        /* 19 */
				}
				OsdWrite(m++);
				OsdWrite(m++, "             No", menusub == 0);
				OsdWrite(m++, "             Yes", menusub == 1);
			}
			else
			{
				menumask = 0x01;
				OsdWrite(m++, " Could not check for");         /* 20 */
				OsdWrite(m++, " updates.");
				OsdWrite(m++);
				int room = OsdGetSize() - m - 2;
				if (room > BIGMIG_UPDATE_WRAP_ROWS) room = BIGMIG_UPDATE_WRAP_ROWS;
				if (room < 1) room = 1;
				nr = bigmig_update_wrap(u->reason[0] ? u->reason : "unknown error", 28, wr, room);
				for (i = 0; i < nr; i++)
				{
					snprintf(s, sizeof(s), " %.28s", wr[i]);
					OsdWrite(m++, s);
				}
				OsdWrite(m++);
				OsdWrite(m++, "              OK", menusub == 0);
			}

			while (m < OsdGetSize()) OsdWrite(m++);
			menustate = MENU_BIGMIG_UPDATE_INPUT;
		}
		break;

	case MENU_BIGMIG_UPDATE_INPUT:
#ifndef BIGMIG_DE25
		update_map_pick = 0;   /* only a pick made on THIS page reaches --install */
		if (update_d_done)
		{
			if (menu || select)
			{
				update_d_done = 0;
				menustate = MENU_BIGMIG_UPDATE_START;
				menusub = 0;
			}
			break;
		}
#endif
		if (menu || (select && !menusub))
		{
			menustate = MENU_BIGMIG_MAIN1;
			menusub = 16;
		}
#ifndef BIGMIG_DE25
		else if (select && bigmig_update_get()->map_ask && menusub >= 1 && menusub <= 4)
		{
			update_map_pick = (char)('a' + menusub - 1);   /* 1 = a, 2 = b, 3 = c, 4 = d (the guest disk only) */
			menustate = MENU_BIGMIG_UPDATE_RUN;
		}
		else if (select && bigmig_update_get()->map_ask)
		{
		}
#endif
		else if (select && menusub == 1)
		{
			menustate = MENU_BIGMIG_UPDATE_RUN;
		}
		break;

	case MENU_BIGMIG_UPDATE_RUN:
		if (cfg.fb_terminal)
		{
			static char upd_cmd[1024];
			menustate = MENU_BIGMIG_UPDATE_RUN2;
			video_chvt(2);
			video_fb_enable(1);
			vga_nag();
#ifndef BIGMIG_DE25
			char upd_map[48] = "";
			if (update_map_pick >= 'a' && update_map_pick <= 'd')
				snprintf(upd_map, sizeof(upd_map), "export BIGMIG_MAP_CONFIRM=%c\n", update_map_pick);
			update_map_ran = update_map_pick;   /* RUN2 needs to know a (d) ran */
			update_map_pick = 0;
			snprintf(upd_cmd, sizeof(upd_cmd),
			         "#!/bin/bash\nexport LC_ALL=en_US.UTF-8\nexport HOME=/root\n%s"
			         "cd \"$(dirname \"%s\")\"\n\"%s\" --install\nEXITSTATUS=$?\n"
			         "echo\necho \"Press any key to continue\"\nexit $EXITSTATUS\n",
			         upd_map, BIGMIG_UPDATE_SCRIPT, BIGMIG_UPDATE_SCRIPT);
#else
			snprintf(upd_cmd, sizeof(upd_cmd),
			         "#!/bin/bash\nexport LC_ALL=en_US.UTF-8\nexport HOME=/root\n"
			         "cd \"$(dirname \"%s\")\"\n\"%s\" --install\nEXITSTATUS=$?\n"
			         "echo\necho \"Press any key to continue\"\nexit $EXITSTATUS\n",
			         BIGMIG_UPDATE_SCRIPT, BIGMIG_UPDATE_SCRIPT);
#endif
			unlink("/tmp/script");
			FileSave("/tmp/script", upd_cmd, strlen(upd_cmd));
			ttystatus = 0;
			ttypid = fork();
			if (!ttypid)
			{
				struct sched_param usp;
				memset(&usp, 0, sizeof(usp));
				usp.sched_priority = 0;
				sched_setscheduler(0, SCHED_OTHER, &usp);   /* see difference 3 above */
				cpu_set_t uset;
				CPU_ZERO(&uset);
				CPU_SET(0, &uset);
				sched_setaffinity(0, sizeof(uset), &uset);
				setsid();
				execl("/sbin/agetty", "/sbin/agetty", "-a", "root", "-l", "/tmp/script",
				      "--nohostname", "-L", "tty2", "linux", NULL);
				_exit(127);
			}
		}
		else
		{
			bigmig_update_set_error("enable FB_TERMINAL first");
			menustate = MENU_BIGMIG_UPDATE_RESULT;
			menusub = 0;
		}
		break;

	case MENU_BIGMIG_UPDATE_RUN2:
		if (ttypid)
		{
			if (waitpid(ttypid, &ttystatus, WNOHANG) > 0)
			{
				ttypid = 0;
				user_io_osd_key_enable(1);
			}
		}
		else
		{
			if ((WIFEXITED(ttystatus) && !WEXITSTATUS(ttystatus)) || (c & UPSTROKE))
			{
				video_menu_bg(user_io_status_get("[3:1]"));
				video_fb_enable(0);
				OsdClear();
				OsdEnable(DISABLE_KEYBOARD);
				menustate = MENU_BIGMIG_UPDATE_START;
				menusub = 0;
#ifndef BIGMIG_DE25
				update_d_done = update_map_ran == 'd' && WIFEXITED(ttystatus) && !WEXITSTATUS(ttystatus);
				update_map_ran = 0;
				if (update_d_done) menustate = MENU_BIGMIG_UPDATE_RESULT;
#endif
			}
		}
		break;

		/******************************************************************/
		/* file selection menu                                            */
		/******************************************************************/
