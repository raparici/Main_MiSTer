/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the core-load lifecycle and the per-core kernel arguments sidecar. */

#ifndef __BIGMIG_FPGA_H__
#define __BIGMIG_FPGA_H__

void bigmig_fpga_before_load(const char *name, const char **cfg);

void bigmig_fpga_blank_soak(void);

void bigmig_sidecar_reconcile(void);

void bigmig_sidecar_ensure(const char *rbf);

const char *bigmig_boot_diagnose(const char **oneline);

void     fpga_bridges(int enable);
uint32_t fpga_mgr_stat(void);                                   /* fpgamgr_regs->stat */
void     fpga_mgr_ctrl_bits(uint32_t clear, uint32_t set);      /* fpgamgr_regs->ctrl RMW */

#endif
