/* SPDX-License-Identifier: MIT */
/* Banana OS: the DCE 11.2 display registers kernel/polaris_kms.c uses (dword
 * offsets, CRTC 0's; the other CRTCs': + CRTCn_REGISTER_OFFSET, vid.h) and
 * their fields - taken unchanged from Linux 4.19's
 * drivers/gpu/drm/amd/include/asic_reg/dce/dce_11_2_d.h and dce_11_2_sh_mask.h,
 * whose notice follows. */
/*
 * DCE_11_2 Register documentation
 *
 * Copyright (C) 2016  Advanced Micro Devices, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
 * AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#ifndef DCE_11_2_KMS_H
#define DCE_11_2_KMS_H
#define mmGRPH_ENABLE                                      0x1a00
#define mmGRPH_CONTROL                                     0x1a01
#define mmGRPH_LUT_10BIT_BYPASS                            0x1a02
#define mmGRPH_SWAP_CNTL                                   0x1a03
#define mmGRPH_PRIMARY_SURFACE_ADDRESS                     0x1a04
#define mmGRPH_SECONDARY_SURFACE_ADDRESS                   0x1a05
#define mmGRPH_PITCH                                       0x1a06
#define mmGRPH_PRIMARY_SURFACE_ADDRESS_HIGH                0x1a07
#define mmGRPH_SECONDARY_SURFACE_ADDRESS_HIGH              0x1a08
#define mmGRPH_SURFACE_OFFSET_X                            0x1a09
#define mmGRPH_SURFACE_OFFSET_Y                            0x1a0a
#define mmGRPH_X_START                                     0x1a0b
#define mmGRPH_Y_START                                     0x1a0c
#define mmGRPH_X_END                                       0x1a0d
#define mmGRPH_Y_END                                       0x1a0e
#define mmGRPH_UPDATE                                      0x1a11
#define mmGRPH_FLIP_CONTROL                                0x1a12
#define mmLB_MEMORY_CTRL                                   0x1ac1
#define mmLB_DESKTOP_HEIGHT                                0x1ac3
#define mmLB_DATA_FORMAT                                   0x1ac0
#define mmVIEWPORT_START                                   0x1b5c
#define mmVIEWPORT_SIZE                                    0x1b5d
#define mmCRTC_MASTER_UPDATE_MODE                          0x1bbe
#define mmCRTC_CONTROL                                     0x1b9c
#define mmCRTC_H_TOTAL                                     0x1b80
#define mmCRTC_V_TOTAL                                     0x1b87
#define mmPIPE0_DMIF_BUFFER_CONTROL                        0x321
#define mmDPG_WATERMARK_MASK_CONTROL                       0x1b32
#define mmDPG_PIPE_URGENCY_CONTROL                         0x1b33
#define mmINPUT_CSC_CONTROL                                0x1a35
#define mmPRESCALE_GRPH_CONTROL                            0x1a2d
#define mmINPUT_GAMMA_CONTROL                              0x1a10
#define mmDC_LUT_CONTROL                                   0x1a80
#define mmDC_LUT_BLACK_OFFSET_BLUE                         0x1a81
#define mmDC_LUT_BLACK_OFFSET_GREEN                        0x1a82
#define mmDC_LUT_BLACK_OFFSET_RED                          0x1a83
#define mmDC_LUT_WHITE_OFFSET_BLUE                         0x1a84
#define mmDC_LUT_WHITE_OFFSET_GREEN                        0x1a85
#define mmDC_LUT_WHITE_OFFSET_RED                          0x1a86
#define mmDC_LUT_RW_MODE                                   0x1a78
#define mmDC_LUT_WRITE_EN_MASK                             0x1a7e
#define mmDC_LUT_RW_INDEX                                  0x1a79
#define mmDC_LUT_30_COLOR                                  0x1a7c
#define mmDEGAMMA_CONTROL                                  0x1a58
#define mmGAMUT_REMAP_CONTROL                              0x1a59
#define mmREGAMMA_CONTROL                                  0x1aa0
#define mmOUTPUT_CSC_CONTROL                               0x1a3c
#define mmDENORM_CONTROL                                   0x1a50
#define mmALPHA_CONTROL                                    0x1abc
#define mmFMT_BIT_DEPTH_CONTROL                            0x1bf2
#define mmDC_GPIO_HPD_A                                    0x488d
#define mmD1VGA_CONTROL                                    0xcc
#define mmD2VGA_CONTROL                                    0xce
#define mmD3VGA_CONTROL                                    0xf8
#define mmD4VGA_CONTROL                                    0xf9
#define mmD5VGA_CONTROL                                    0xfa
#define mmD6VGA_CONTROL                                    0xfb

#define LB_MEMORY_CTRL__LB_MEMORY_CONFIG_MASK                            0x300000
#define LB_MEMORY_CTRL__LB_MEMORY_CONFIG__SHIFT                          0x14
#define PIPE0_DMIF_BUFFER_CONTROL__DMIF_BUFFERS_ALLOCATED_MASK           0x7
#define PIPE0_DMIF_BUFFER_CONTROL__DMIF_BUFFERS_ALLOCATED__SHIFT         0x0
#define PIPE0_DMIF_BUFFER_CONTROL__DMIF_BUFFERS_ALLOCATION_COMPLETED_MASK 0x10
#define PIPE0_DMIF_BUFFER_CONTROL__DMIF_BUFFERS_ALLOCATION_COMPLETED__SHIFT 0x4
#define DPG_WATERMARK_MASK_CONTROL__URGENCY_WATERMARK_MASK_MASK          0x700
#define DPG_WATERMARK_MASK_CONTROL__URGENCY_WATERMARK_MASK__SHIFT        0x8
#define DPG_PIPE_URGENCY_CONTROL__URGENCY_LOW_WATERMARK_MASK             0xffff
#define DPG_PIPE_URGENCY_CONTROL__URGENCY_LOW_WATERMARK__SHIFT           0x0
#define DPG_PIPE_URGENCY_CONTROL__URGENCY_HIGH_WATERMARK_MASK            0xffff0000
#define DPG_PIPE_URGENCY_CONTROL__URGENCY_HIGH_WATERMARK__SHIFT          0x10
#define INPUT_CSC_CONTROL__INPUT_CSC_GRPH_MODE_MASK                      0x3
#define INPUT_CSC_CONTROL__INPUT_CSC_GRPH_MODE__SHIFT                    0x0
#define PRESCALE_GRPH_CONTROL__GRPH_PRESCALE_BYPASS_MASK                 0x10
#define PRESCALE_GRPH_CONTROL__GRPH_PRESCALE_BYPASS__SHIFT               0x4
#define INPUT_GAMMA_CONTROL__GRPH_INPUT_GAMMA_MODE_MASK                  0x1
#define INPUT_GAMMA_CONTROL__GRPH_INPUT_GAMMA_MODE__SHIFT                0x0
#define DEGAMMA_CONTROL__GRPH_DEGAMMA_MODE_MASK                          0x3
#define DEGAMMA_CONTROL__GRPH_DEGAMMA_MODE__SHIFT                        0x0
#define DEGAMMA_CONTROL__CURSOR_DEGAMMA_MODE_MASK                        0x3000
#define DEGAMMA_CONTROL__CURSOR_DEGAMMA_MODE__SHIFT                      0xc
#define DEGAMMA_CONTROL__CURSOR2_DEGAMMA_MODE_MASK                       0x300
#define DEGAMMA_CONTROL__CURSOR2_DEGAMMA_MODE__SHIFT                     0x8
#define GAMUT_REMAP_CONTROL__GRPH_GAMUT_REMAP_MODE_MASK                  0x3
#define GAMUT_REMAP_CONTROL__GRPH_GAMUT_REMAP_MODE__SHIFT                0x0
#define REGAMMA_CONTROL__GRPH_REGAMMA_MODE_MASK                          0x7
#define REGAMMA_CONTROL__GRPH_REGAMMA_MODE__SHIFT                        0x0
#define OUTPUT_CSC_CONTROL__OUTPUT_CSC_GRPH_MODE_MASK                    0x7
#define OUTPUT_CSC_CONTROL__OUTPUT_CSC_GRPH_MODE__SHIFT                  0x0
#define ALPHA_CONTROL__CURSOR_ALPHA_BLND_ENA_MASK                        0x2
#define ALPHA_CONTROL__CURSOR_ALPHA_BLND_ENA__SHIFT                      0x1
#define GRPH_CONTROL__GRPH_DEPTH_MASK                                    0x3
#define GRPH_CONTROL__GRPH_DEPTH__SHIFT                                  0x0
#define GRPH_CONTROL__GRPH_FORMAT_MASK                                   0x700
#define GRPH_CONTROL__GRPH_FORMAT__SHIFT                                 0x8
#define GRPH_CONTROL__GRPH_ARRAY_MODE_MASK                               0xf00000
#define GRPH_CONTROL__GRPH_ARRAY_MODE__SHIFT                             0x14
#define GRPH_CONTROL__GRPH_PIPE_CONFIG_MASK                              0x1f000000
#define GRPH_CONTROL__GRPH_PIPE_CONFIG__SHIFT                            0x18
#define GRPH_LUT_10BIT_BYPASS__GRPH_LUT_10BIT_BYPASS_EN_MASK             0x100
#define GRPH_LUT_10BIT_BYPASS__GRPH_LUT_10BIT_BYPASS_EN__SHIFT           0x8
#define GRPH_FLIP_CONTROL__GRPH_SURFACE_UPDATE_H_RETRACE_EN_MASK         0x1
#define GRPH_FLIP_CONTROL__GRPH_SURFACE_UPDATE_H_RETRACE_EN__SHIFT       0x0
#define GRPH_UPDATE__GRPH_UPDATE_LOCK_MASK                               0x10000
#define GRPH_UPDATE__GRPH_UPDATE_LOCK__SHIFT                             0x10
#define FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_EN_MASK                      0x1
#define FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_EN__SHIFT                    0x0
#define FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_DEPTH_MASK                   0x30
#define FMT_BIT_DEPTH_CONTROL__FMT_TRUNCATE_DEPTH__SHIFT                 0x4
#define LB_DATA_FORMAT__INTERLEAVE_EN_MASK                               0x8
#define LB_DATA_FORMAT__INTERLEAVE_EN__SHIFT                             0x3
#define CRTC_CONTROL__CRTC_MASTER_EN_MASK                                0x1
#define CRTC_CONTROL__CRTC_MASTER_EN__SHIFT                              0x0
#endif
