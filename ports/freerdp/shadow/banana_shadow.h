/* SPDX-License-Identifier: Apache-2.0 */
#ifndef FREERDP_SERVER_SHADOW_BANANA_H
#define FREERDP_SERVER_SHADOW_BANANA_H

#include <freerdp/server/shadow.h>

typedef struct
{
	rdpShadowSubsystem base;
	HANDLE thread;
	HANDLE stopEvent;
	UINT32 width, height, stride;
	BYTE* frame;               /* the screen as last read (0x00RRGGBB: BGRX32) */
} bananaShadowSubsystem;

#endif
