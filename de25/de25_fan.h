/*
 * de25_fan.h -- the DE25-Nano's fan: Main sets the policy, the board's fan controller runs the loop.
 *
 * Ruben Aparicio (@raparici). Part of the DE25 / Agilex 5 platform layer of Main_MiSTer (Misterio-DE25). GPL-3.0,
 * like the rest of Main_MiSTer.
 */

#ifndef DE25_FAN_H
#define DE25_FAN_H

void de25_fan_init();          // after user_io_init(): the core is up (on the DE25 every core load restarts Main)
void de25_fan_poll();          // from the main loop; does its work once a second
void de25_fan_before_load();   // from fpga_load_rbf(), before the fabric is replaced
int  de25_fan_info(char *s, int len);   // one OSD line (" Fan 30% 4540rpm  Die 41C": the hottest SDM input); 0 = nothing to show

#endif
