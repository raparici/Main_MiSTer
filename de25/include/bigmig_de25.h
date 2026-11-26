/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    This Source Code Form is subject to the terms of the
    Mozilla Public License, v. 2.0. If a copy of the MPL was not distributed
    with this file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

/* The BigMig DE25 contract: the memory windows and pages shared by the Emu68 board layer, the Main and bigmig_amp.ko. */

#ifndef BIGMIG_DE25_H
#define BIGMIG_DE25_H

#define BM25_MAINFB_SIZE        0x02000000UL    /* Main's framebuffer block, 32 MB                 */
#define BM25_OWN_PA             0x9D800000UL    /* what the module maps and starts into           */
#define BM25_OWN_SIZE           0x22800000UL    /* 552 MB, to the end of the HPS DDR              */
#define BM25_MAINFB_PA          (BM25_OWN_PA - BM25_MAINFB_SIZE)   /* 0x9B800000, right below OWN */
#define BM25_CARVE_PA           BM25_MAINFB_PA  /* the two DT reservations, together: 584 MB       */
#define BM25_CARVE_SIZE         (BM25_MAINFB_SIZE + BM25_OWN_SIZE)

#define BM25_CONTRACT_PA        BM25_OWN_PA     /* 1 MB, Normal non-cacheable everywhere         */
#define BM25_CONTRACT_SIZE      0x00100000UL

#define BM25_STAGE_PA           (BM25_OWN_PA + 0x00100000UL)   /* staging area written by Main, read by Emu68 */
#define BM25_STAGE_ROM_PA       (BM25_OWN_PA + 0x00100000UL)   /* 512 KB: m68k $F80000-$FFFFFF                */
#define BM25_STAGE_ROM_SIZE     0x00080000UL
#define BM25_STAGE_EXTROM_PA    (BM25_OWN_PA + 0x00180000UL)   /* 512 KB: m68k $E00000-$E7FFFF (1 MB ROMs)    */
#define BM25_STAGE_EXTROM_SIZE  0x00080000UL
#define BM25_STAGE_DTB_PA       (BM25_OWN_PA + 0x00200000UL)   /* the synthetic DTB handed to Emu68 in x0     */
#define BM25_STAGE_DTB_SIZE     0x00010000UL
#define BM25_STAGE_END          (BM25_OWN_PA + 0x00300000UL)   /* the loader washes STAGE_PA .. STAGE_END      */

#define BM25_EMU68_MEM_PA       (BM25_OWN_PA + 0x00400000UL)    /* 0x9DC00000: after OWN's first 4 MB */
#define BM25_EMU68_MEM_SIZE     (BM25_OWN_SIZE - 0x00400000UL)  /* 548 MB to 0xC0000000 (2.0: 508 MB at
                                                                   0xA0400000; 1.x: 448 MB at 0xA4000000) */
#define BM25_EMU68_TEXT_OFFSET  0x00080000UL
#define BM25_EMU68_IMAGE_PA     (BM25_EMU68_MEM_PA + BM25_EMU68_TEXT_OFFSET)
#define BM25_EMU68_IMAGE_MAX    0x01000000UL    /* 16 MB; today's image is ~4 MB                 */
#define BM25_EMU68_ENTRY_PA     BM25_EMU68_IMAGE_PA

#define BM25_FAST_Z3_PA         BM25_EMU68_MEM_PA                          /* 0x9DC00000: the node's bottom */
#define BM25_FAST_Z3_SIZE       0x10000000UL    /* 256 MB                                        */
#define BM25_FAST_Z3_M68K       0x40000000UL    /* the boot pre-map: the first Zorro III slot    */
#define BM25_FAST_Z3B_PA        (BM25_FAST_Z3_PA + BM25_FAST_Z3_SIZE)       /* 0xADC00000: right above #1   */
#define BM25_FAST_Z3B_SIZE      0x04000000UL

#define BM25_A3D_PA             (BM25_FAST_Z3B_PA + BM25_FAST_Z3B_SIZE)     /* 0xB1C00000                     */
#define BM25_A3D_SIZE           0x04000000UL    /* 64 MB                                         */

#define BM25_HDFBOX_PA          (BM25_OWN_PA + 0x00300000UL)   /* 0x9DB00000, = BM25_STAGE_END */
#define BM25_HDFBOX_SIZE        0x00001000UL
#define BM25_HDFBOX_MAGIC       0x424D4844u     /* 'BMHD', the DE10's value                      */

#define BM25_SHARE_PA           (BM25_OWN_PA + 0x00310000UL)   /* 0x9DB10000 */
#define BM25_SHARE_SIZE         0x00002000UL
#define BM25_SHARE_M68K         0x00DD4000UL

#define BM25_ZZ9000_VRAM_PA     (BM25_A3D_PA + BM25_A3D_SIZE)
#define BM25_ZZ9000_VRAM_SIZE   0x04000000UL    /* 64 MB: the ZZ9000.card driver's own layout needs it all */

#define BM25_ZZNET_PA           (BM25_OWN_PA + 0x00320000UL)   /* 0x9DB20000 */
#define BM25_ZZNET_SIZE         0x00011000UL    /* two rings of 16 x 2 KB, then the 4 KB control page */

#define BM25_UAESND_PA          (BM25_OWN_PA + 0x00340000UL)   /* 0x9DB40000 */
#define BM25_UAESND_SIZE        0x00011000UL    /* the ring, then the 4 KB control page                */
#define BM25_MHI_PA             (BM25_OWN_PA + 0x00360000UL)   /* 0x9DB60000 */
#define BM25_MHI_SIZE           0x00030000UL    /* control page, SRC ring, PCM ring: 64 KB apart       */

/* The A76 that leaves Linux for Emu68: cpu2, MPIDR Aff1 = 2. */
#define BM25_EMU68_MPIDR        0x200UL

#define BM25_SPI_DB_HD          81u     /* bigmigHD: a command submitted (seq_req moved)            */
#define BM25_SPI_DB_SHARE       82u     /* the MiSTer Share: the guest wrote the request flag word   */
#define BM25_SPI_DB_ZZNET       83u     /* ZZ9000Net: a TX frame handed to the ring (tick-granular) */
#define BM25_SPI_DB_UAESND      84u     /* reserved: bigmigAHI's pump is rate-driven, nothing rings */
#define BM25_SPI_DB_MHI         85u     /* reserved: MHI's decoder is rate-driven, nothing rings    */

#define BM25_SEAM_PA_DEFAULT    0x40000000UL
#define BM25_SEAM_SIZE          0x02000000UL    /* the seam's 25-bit offset map                  */

/* ---------------------------------------------------------------------------------------------
   The contract block (offsets from BM25_CONTRACT_PA)
   --------------------------------------------------------------------------------------------- */
#define BM25_HEALTH_OFF         0x0000          /* 4 KB: written by Emu68 only                   */
#define BM25_LAUNCH_OFF         0x1000          /* 4 KB: written by Main only                    */
#define BM25_LOG_OFF            0x2000          /* the rest: Emu68's serial log ring             */
#define BM25_LOG_SIZE           (BM25_CONTRACT_SIZE - BM25_LOG_OFF)

/* HEALTH page, 32-bit big-endian words at byte offsets: */
#define BM25_H_HEALTH           0x00    /* stage word, see below                                 */
#define BM25_H_HEARTBEAT        0x04    /* free-running, bumped by the running JIT: liveness     */
#define BM25_H_MAGIC            0x08    /* BM25_FW_MAGIC once the page is valid                  */
#define BM25_H_VERSION          0x0C    /* contract version, BM25_CONTRACT_VERSION               */
#define BM25_H_BUILD            0x10    /* 32 bytes, ASCII, NUL-padded: the image's build id     */
#define BM25_H_ENTRIES          0x30    /* times this image has been entered since the stage     */
#define BM25_H_MPIDR            0x34    /* MPIDR_EL1 of the core that runs it (low 32 bits)      */
#define BM25_H_MIDR             0x38    /* MIDR_EL1                                              */
#define BM25_H_CORE_MHZ         0x3C    /* measured core clock                                   */
#define BM25_H_CNTFRQ           0x40    /* CNTFRQ_EL0                                            */
#define BM25_H_EL               0x44    /* exception level at entry (1, 2)                       */
#define BM25_H_SEAM_GIVEUPS     0x48    /* transport cycles still CERR after every retry         */
#define BM25_H_SERRORS          0x4C    /* SErrors taken: counted, never a guest NMI             */
#define BM25_H_SERROR_ESR       0x50    /* ESR_EL1 of the last one                               */
#define BM25_H_EXT_RESETS       0x54    /* external chipset resets latched by the seam           */
/* bigmigHD (contract 1.1): the DE10's ring counters (+0x2E0 / +0x300 of its health mirror). */
#define BM25_H_HD_RINGS         0x58    /* doorbell writes accepted as a command                 */
#define BM25_H_HD_REJECTS       0x5C    /* transfers refused (buffer not in fast RAM): an I/O error -- the driver's Init() beacons are not counted */
#define BM25_H_HD_MAXPOLLS      0x60    /* most polls one command took                           */
#define BM25_H_HD_ABANDONED     0x64    /* rings while the previous command was still pending    */
#define BM25_H_INT7             0x68    /* level-7 interrupts delivered (the cart's int7, edge; one IACK cycle each) */
#define BM25_H_IPL_IRQS         0x6C    /* IPL changes taken as a GIC SPI on this core (bigmig,ipl-spi in the DTB)  */
#define BM25_H_PARK            0x70    /* the park beacon, 8 words:                             */
                                        /* [0] BM25_PARK_MAGIC [1] kind [2..5] a..d              */
                                        /* [6] ELR low 32 bits [7] m68k PC                       */
#define BM25_H_PARK_WORDS       8
#define BM25_H_A3D              0x90
#define BM25_H_A3D_WORDS        6
#define BM25_A3D_MAGIC          0x41334431u     /* 'A3D1', the DE10's value                      */
#define BM25_H_JIT              0xC0    /* 8 words:                                              */
                                        /* [0] BM25_JIT_MAGIC, written last                      */
                                        /* [1] the BM25_L_JIT_SEQ last applied (the ACK)         */
                                        /* [2] flags, BM25_JF_* below                            */
                                        /* [3] upstream's JIT_CONTROL in force (the depth in     */
                                        /*     bits 24-31, 0 = 256; the loop count in bits 4-7,  */
                                        /*     0 = 16)                                           */
                                        /* [4] upstream's JIT_CONTROL2 in force (bit 0 chip      */
                                        /*     slowdown, 1 DBF, 3-7 CCRD, 8-10 cs_dist - 1, 11   */
                                        /*     blitwait)                                         */
                                        /* [5] bits 0-8 the OSD's (base) depth, bits 16-24 the   */
                                        /*     NOCACHE window depth (0 = no window)              */
                                        /* [6] guest CACR.IE 1 -> 0 edges seen  [7] 0 -> 1 edges */
#define BM25_H_JIT_WORDS        8
#define BM25_JIT_MAGIC          0x4A4C5631u     /* 'JLV1'                                        */
#define BM25_JF_GUEST_OVERRIDE  0x1u    /* a field the OSD owns differs from what it asked: the guest */
                                        /* wrote JITCTRL / JITCTRL2 (EmuControl, under Accept)   */
#define BM25_JF_CACHE_OFF       0x2u    /* the guest has CACR.IE clear: upstream's uncached,     */
                                        /* CRC-verified dispatch (the DE10's "Verify (Guest)")   */
#define BM25_JF_TEMP_DEPTH      0x4u
#define BM25_JF_GUEST_IGNORE    0x8u    /* Guest Req: Ignore in force (bm25_guest_ignore)        */
#define BM25_JF_LIVE            0x10u   /* this image applies BM25_L_JIT_* while the guest runs  */
#define BM25_JF_VERIFY          0x20u   /* every dispatch CRC-verified by our choice (the OSD's   */
                                        /* "Verify (NoCache)", or the guest's MMU below)         */
#define BM25_JF_MMU_NC          0x40u   /* the guest's MMU / ITT marks its BaseMem code NonCach- */
                                        /* able (WHDLoad on a 68040): treated as a CACR.IE clear */
#define BM25_JF_CACHE_ROW       0x80u
#define BM25_H_JIT2             0xE0    /* 11 words:                                             */
                                        /* [0] BM25_JIT2_MAGIC, written last                     */
                                        /* [1] the guest's last CACR write (as stored)           */
                                        /* [2] bits 0-15 the TC the guest WROTE (E = bit 15: the */
                                        /*     MMU it asked for; upstream never turns it on),    */
                                        /*     bits 16-31 the count of CACR writes               */
                                        /* [3] ITT0 [4] ITT1 [5] SRP [6] URP                     */
                                        /* [7] the last descriptor the BaseMem probe ended on    */
                                        /* [8] bits 0-1 the JIT Cache row in force (0 Normal =   */
                                        /*     soft flush, 1 Hard, 2 Verify), bit 2 Main turned  */
                                        /*     the MMU reading off, bits 4-7 the walk's state    */
                                        /*     (0 none, 1 ITT, 2 tables, 3 a table outside the   */
                                        /*     fast RAM, 4 invalid, 5 8 KB pages), bits 8-15 the */
                                        /*     Blt Pace code in force, bits 16-31                */
                                        /*     the count of BM25_JF_MMU_NC changes               */
                                        /* [9] DTT0 [10] DTT1                                    */
#define BM25_H_JIT2_WORDS       11
#define BM25_JIT2_MAGIC         0x4A4C5632u     /* 'JLV2'                                        */

#define BM25_FW_MAGIC           0x45363844u     /* 'E68D'                                        */
#define BM25_CONTRACT_VERSION   0x00030000u
#define BM25_PARK_MAGIC         0x9A4CDEADu     /* the DE10's value: one meaning across boards   */

/* Stage words (BM25_H_HEALTH). The DE10's 0xB007/0xB008 shapes are kept on purpose, so a reader
   who knows one board reads the other. */
#define BM25_HS_ENTERED         0xB0070001u     /* first C code ran                              */
#define BM25_HS_MMU_ON          0xB0070002u     /* MMU and caches on                             */
#define BM25_HS_DT_OK           0xB0070003u     /* DTB parsed, contract found                    */
#define BM25_HS_M68K_START      0xB0070004u     /* about to enter the guest                      */
#define BM25_HS_DISPATCH(n)     (0xB0080000u | ((n) & 0xFFFFu))  /* JIT dispatching            */
#define BM25_HS_PARKED(kind)    (0xB00F0000u | ((kind) & 0xFFFFu))
#define BM25_HS_STOPPED         0xB00E0001u     /* left by a cooperative stop, just before CPU_OFF */
#define BM25_HS_RESET           0xB00E0002u

/* Park kinds (BM25_H_PARK[1] and the low half of a PARKED stage word). */
#define BM25_PK_SYNC_EXC        0x0001  /* unexpected synchronous exception: a=ESR b=FAR        */
                                        /* (low) c=FAR high d=ELR high; the beacon's [6] = ELR  */
#define BM25_PK_SEAM_TIMEOUT    0x0002  /* the seam did not retire a cycle: a=offset b=status   */
#define BM25_PK_NO_DTB          0x0003  /* x0 did not point at a valid DTB                      */
#define BM25_PK_ASSERT          0x0004  /* an internal check failed: a=line                     */
#define BM25_PK_NO_SEAM         0x0005  /* a chip access with no seam in the DTB: a=m68k address  */
                                        /* b=size c=1 write/0 read. Expected on a launch made    */
                                        /* without the BigMig core: it proves the boot path up   */
                                        /* to the guest's first chipset access, touching nothing */
#define BM25_PK_SERROR          0x0006  /* an SError storm: a=ESR b=count                       */
#define BM25_PK_M68K_EXC(v)     (0x0100 | ((v) & 0xFF))  /* unhandled guest vector v            */

/* LAUNCH page, written by Main (big-endian like everything else): */
#define BM25_L_MAGIC            0x00    /* BM25_LAUNCH_MAGIC: Main has filled the page          */
#define BM25_L_REQUEST          0x04    /* 0 = run; BM25_REQ_STOP = park and PSCI CPU_OFF       */
#define BM25_L_GENERATION       0x08    /* bumped by Main at every launch                       */
#define BM25_L_ROM_SIZE         0x0C    /* bytes valid at BM25_STAGE_ROM_PA (256K or 512K)      */
#define BM25_L_EXTROM_SIZE      0x10    /* bytes valid at BM25_STAGE_EXTROM_PA (0 = none)       */
#define BM25_L_FEATURES         0x14    /* reserved for the DE10's FTR1 equivalent              */
#define BM25_L_HOST_TEMP_MC     0x18    /* s32: the die temperature in milli-degrees Celsius      */
#define BM25_L_HOST_MHZ         0x1C    /* u32: the A76 clock Main believes (the Host Speed row)   */
#define BM25_L_HOST_NAME        0x20    /* 32 bytes, ASCII, NUL-padded: the board's name         */
#define BM25_L_HOST_NAME_LEN    32
#define BM25_L_JIT_SEQ          0x40    /* u32: bumped by Main after the two words, never 0       */
#define BM25_L_JIT_A            0x44    /* bits 0-8 depth 1..256 (upstream's ICNT), bits 9-17 the */
                                        /* NOCACHE window depth (0 = none), bits 18-22 CCRD 0-31, */
                                        /* bits 24-28 the loop count 1..16 (0 = leave as it is)   */
#define BM25_L_JIT_B            0x48

#define BM25_LIVE_OFF           0x2000          /* after the 4 KB ROM and the 4 KB tree            */
#define BM25_LIVE_MAGIC         0x424D3235u     /* 'BM25'                                          */
#define BM25_LV_MAGIC           0x00
#define BM25_LV_TEMP_MC         0x04            /* s32, from BM25_L_HOST_TEMP_MC                   */
#define BM25_LV_HOST_MHZ        0x08            /* u32, from BM25_L_HOST_MHZ                       */
#define BM25_LV_UPTIME_S        0x0C            /* u32, seconds since this image was entered      */
#define BM25_LV_NAME            0x10            /* 32 bytes, from BM25_L_HOST_NAME                 */
#define BM25_LV_SIZE            0x30

#define BM25_LAUNCH_MAGIC       0x424D4C41u     /* 'BMLA'                                        */
#define BM25_REQ_STOP           0x53544F50u     /* 'STOP'                                        */

/* LOG ring at BM25_LOG_OFF: a header of 4 big-endian words, then the bytes.
   [0] BM25_LOG_MAGIC [1] data size in bytes [2] total bytes ever written (the writer's index;
   position = total % size) [3] reserved. The reader copies from (total - size) .. total. */
#define BM25_LOG_MAGIC          0x424D4C47u     /* 'BMLG'                                        */
#define BM25_LOG_HDR            16

#endif /* BIGMIG_DE25_H */
