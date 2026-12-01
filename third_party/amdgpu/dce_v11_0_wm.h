/* SPDX-License-Identifier: MIT */
/* Banana OS: Linux's DCE 11 display watermarks (dce_v11_0_wm.c) */
#ifndef DCE_V11_0_WM_H
#define DCE_V11_0_WM_H
#include "../../kernel/types.h"
struct dce11_wm_in {
	uint32_t clock_khz, htotal, hdisplay;   /* the mode */
	uint32_t mclk_khz, sclk_khz;            /* memory, engine clocks */
	uint32_t dram_channels, lb_size, num_heads;
};
struct dce11_wm_out {
	uint32_t line_time, latency;            /* ns: DPG_PIPE_URGENCY_CONTROL's high and low marks */
	uint32_t lb_vblank_lead_lines;
	int linux_forces_high;                  /* (Linux's checks would ask for high priority) */
};
void dce11_wm_compute(const struct dce11_wm_in *in, struct dce11_wm_out *out);
#endif
