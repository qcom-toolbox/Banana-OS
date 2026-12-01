/* SPDX-License-Identifier: GPL-3.0-or-later */
/* tools/tests/polaris_kms.c reads the DCE 11.2 tables' parameters through
 * its own copies of their layouts (its unit has radeon's older atombios.h,
 * as kernel/radeon_atom.c): here they are checked against amdgpu's
 * (third_party/amdgpu/atombios.h, what kernel/polaris_kms.c is built
 * with), and amdgpu's table indices are handed over to be compared with
 * radeon's. */
#include <stddef.h>
#include "../../kernel/types.h"
#include "../../third_party/radeon/atom-types.h"
#include "../../third_party/amdgpu/atombios.h"
#include "polaris_kms_layout.h"

#define SAME(t, f, o) _Static_assert(offsetof(t, f) == (o), #t "." #f)
SAME(PIXEL_CLOCK_PARAMETERS_V7, ulPixelClock, offsetof(t_pix7, clock));
SAME(PIXEL_CLOCK_PARAMETERS_V7, ucPpll, offsetof(t_pix7, ppll));
SAME(PIXEL_CLOCK_PARAMETERS_V7, ucTransmitterID, offsetof(t_pix7, tx_id));
SAME(PIXEL_CLOCK_PARAMETERS_V7, ucEncoderMode, offsetof(t_pix7, enc_mode));
SAME(PIXEL_CLOCK_PARAMETERS_V7, ucMiscInfo, offsetof(t_pix7, misc));
SAME(PIXEL_CLOCK_PARAMETERS_V7, ucCRTC, offsetof(t_pix7, crtc));
SAME(DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6, ucPhyId, offsetof(t_tx6, phy));
SAME(DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6, ucAction, offsetof(t_tx6, action));
SAME(DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6, ucDigMode, offsetof(t_tx6, mode));
SAME(DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6, ucLaneNum, offsetof(t_tx6, lanes));
SAME(DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6, ulSymClock, offsetof(t_tx6, sym_clock));
SAME(DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6, ucHPDSel, offsetof(t_tx6, hpd));
SAME(DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6, ucDigEncoderSel, offsetof(t_tx6, dig_sel));
SAME(DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6, ucConnObjId, offsetof(t_tx6, conn));
SAME(ENCODER_STREAM_SETUP_PARAMETERS_V5, ucDigId, offsetof(t_dig5, dig));
SAME(ENCODER_STREAM_SETUP_PARAMETERS_V5, ucAction, offsetof(t_dig5, action));
SAME(ENCODER_STREAM_SETUP_PARAMETERS_V5, ucDigMode, offsetof(t_dig5, mode));
SAME(ENCODER_STREAM_SETUP_PARAMETERS_V5, ucLaneNum, offsetof(t_dig5, lanes));
SAME(ENCODER_STREAM_SETUP_PARAMETERS_V5, ulPixelClock, offsetof(t_dig5, pixel_clock));
SAME(ENCODER_STREAM_SETUP_PARAMETERS_V5, ucBitPerColor, offsetof(t_dig5, bpc));
SAME(ENCODER_STREAM_SETUP_PARAMETERS_V5, ucLinkRateIn270Mhz, offsetof(t_dig5, link_rate));
SAME(DP_PANEL_MODE_SETUP_PARAMETERS_V5, ucPanelMode, offsetof(t_dig5, mode));
SAME(SELECT_CRTC_SOURCE_PARAMETERS_V3, ucCRTC, offsetof(t_src3, crtc));
SAME(SELECT_CRTC_SOURCE_PARAMETERS_V3, ucEncoderID, offsetof(t_src3, enc_id));
SAME(SELECT_CRTC_SOURCE_PARAMETERS_V3, ucEncodeMode, offsetof(t_src3, mode));
SAME(SELECT_CRTC_SOURCE_PARAMETERS_V3, ucDstBpc, offsetof(t_src3, bpc));
SAME(ENABLE_DISP_POWER_GATING_PS_ALLOCATION, ucDispPipeId, offsetof(t_pg, pipe));
SAME(ENABLE_DISP_POWER_GATING_PS_ALLOCATION, ucEnable, offsetof(t_pg, enable));

void amdgpu_indices(int* out) {
    int k = 0;
#define I(t) out[k++] = GetIndexIntoMasterTable(COMMAND, t)
    I(SetPixelClock); I(SelectCRTC_Source); I(DIGxEncoderControl); I(UNIPHYTransmitterControl);
    I(EnableDispPowerGating); I(EnableScaler); I(SetCRTC_OverScan); I(SetCRTC_UsingDTDTiming);
    I(EnableCRTC); I(BlankCRTC); I(UpdateCRTC_DoubleBufferRegisters); I(DPEncoderService);
    I(ProcessAuxChannelTransaction); I(ProcessI2cChannelTransaction);
    out[k++] = ATOM_DP_DTO; out[k++] = ATOM_COMBOPHY_PLL0;
    out[k++] = ATOM_ENCODER_CMD_STREAM_SETUP; out[k++] = ATOM_ENCODER_CMD_SETUP_PANEL_MODE;
    out[k++] = ATOM_ENCODER_CMD_DP_LINK_TRAINING_START; out[k++] = ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN1;
    out[k++] = ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN2; out[k++] = ATOM_ENCODER_CMD_DP_LINK_TRAINING_PATTERN3;
    out[k++] = ATOM_ENCODER_CMD_DP_LINK_TRAINING_COMPLETE; out[k++] = ATOM_ENCODER_CMD_DP_VIDEO_ON;
    out[k++] = ATOM_ENCODER_CMD_DP_VIDEO_OFF; out[k++] = ATOM_TRANSMITTER_ACTION_SETUP_VSEMPH;
    out[k++] = ATOM_TRANSMITTER_ACTION_INIT; out[k++] = PIXEL_CLOCK_V7_MISC_DVI_DUALLINK_EN;
#undef I
}
