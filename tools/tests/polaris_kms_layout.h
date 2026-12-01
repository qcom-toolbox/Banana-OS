/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The DCE 11.2 table parameters as tools/tests/polaris_kms.c reads them
 * (checked against amdgpu's atombios.h by polaris_kms_layout.c) */
#ifndef POLARIS_KMS_LAYOUT_H
#define POLARIS_KMS_LAYOUT_H
#pragma pack(push, 1)
typedef struct { uint32_t clock; uint8_t ppll, tx_id, enc_mode, misc, crtc, deep, res[2]; uint32_t res2; } t_pix7;   /* SetPixelClock 1.7 */
typedef struct { uint8_t phy, action, mode, lanes; uint32_t sym_clock; uint8_t hpd, dig_sel, conn, res; uint32_t res2; } t_tx6;   /* UNIPHYTransmitterControl 1.6 */
typedef struct { uint8_t dig, action, mode, lanes; uint32_t pixel_clock; uint8_t bpc, link_rate, res[2]; } t_dig5;   /* DIGxEncoderControl 1.5 (mode: also the panel mode) */
typedef struct { uint8_t crtc, enc_id, mode, bpc; } t_src3;   /* SelectCRTC_Source 1.3 */
typedef struct { uint8_t pipe, enable, pad[2]; uint32_t res[4]; } t_pg;   /* EnableDispPowerGating */
#pragma pack(pop)
/* amdgpu's table indices and constants, in this order (polaris_kms_layout.c) */
enum { L_PIX, L_SRC, L_DIG, L_TX, L_PG, L_SCALER, L_OVERSCAN, L_DTD, L_EN, L_BLANK, L_LOCK, L_DPSVC, L_AUX, L_I2C,
       L_DP_DTO, L_COMBOPHY_PLL0, L_STREAM_SETUP, L_PANEL_MODE, L_TRAIN_START, L_TP1, L_TP2, L_TP3, L_TRAIN_DONE,
       L_VIDEO_ON, L_VIDEO_OFF, L_VSEMPH, L_TX_INIT, L_DUALLINK, L_COUNT };
void amdgpu_indices(int* out);
#endif
