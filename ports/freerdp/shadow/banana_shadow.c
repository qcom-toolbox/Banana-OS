/* SPDX-License-Identifier: Apache-2.0 */
/*
 * FreeRDP shadow server: Banana OS's screen (ports/freerdp).
 *
 * The desktop's screen as the kernel shows it, read with the root-only
 * screen_read call (one monitor), compared with what clients have (the
 * changed area is sent), and the clients' keyboard and mouse put in with
 * input_inject as if they came from this machine's own devices. Logins
 * (TLS, the Client Info PDU's name and password): only the user logged in
 * on the desktop (/proc/session), with that user's password - the rule the
 * kernel's own server had. The server runs as root (rdpd start).
 */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <winpr/crt.h>
#include <winpr/synch.h>
#include <winpr/thread.h>
#include <winpr/sysinfo.h>
#include <freerdp/log.h>
#include <freerdp/codec/color.h>
#include <freerdp/codec/region.h>
#include <freerdp/server/server-common.h>

#include "../shadow_subsystem.h"
#include "../shadow_surface.h"
#include "../shadow_capture.h"
#include "../shadow_client.h"
#include "../shadow_encoder.h"

#include "banana_shadow.h"

#define TAG SERVER_TAG("shadow.banana")

/* (FreeRDP's names: PTR_FLAGS_*, KBD_FLAGS_*) */
#include <freerdp/input.h>

static int g_buttons;

static BOOL banana_input_synchronize(WINPR_ATTR_UNUSED rdpShadowSubsystem* sub,
                                     WINPR_ATTR_UNUSED rdpShadowClient* client,
                                     WINPR_ATTR_UNUSED UINT32 flags)
{
	return TRUE;     /* (the lock keys stay as this machine has them) */
}

static BOOL banana_input_keyboard(WINPR_ATTR_UNUSED rdpShadowSubsystem* sub,
                                  WINPR_ATTR_UNUSED rdpShadowClient* client, UINT16 flags,
                                  UINT8 code)
{
	int sc = code & 0x7F;
	if (flags & KBD_FLAGS_EXTENDED)
		sc |= 0x100;
	return __banana->input_inject(BANANA_INJECT_KEY, sc, (flags & KBD_FLAGS_RELEASE) ? 0 : 1, 0) ==
	       0;
}

static BOOL banana_input_unicode(WINPR_ATTR_UNUSED rdpShadowSubsystem* sub,
                                 WINPR_ATTR_UNUSED rdpShadowClient* client,
                                 WINPR_ATTR_UNUSED UINT16 flags, WINPR_ATTR_UNUSED UINT16 code)
{
	return TRUE;     /* (no Unicode input on Banana OS's keyboard: scancodes only) */
}

static BOOL banana_input_mouse(rdpShadowSubsystem* sub, WINPR_ATTR_UNUSED rdpShadowClient* client,
                               UINT16 flags, UINT16 x, UINT16 y)
{
	if (flags & PTR_FLAGS_WHEEL)
	{
		/* (RDP's positive: away from the user - up; Banana OS's +: down) */
		return __banana->input_inject(BANANA_INJECT_WHEEL,
		                              (flags & PTR_FLAGS_WHEEL_NEGATIVE) ? 1 : -1, 0, 0) == 0;
	}
	const int down = (flags & PTR_FLAGS_DOWN) != 0;
	if (flags & PTR_FLAGS_BUTTON1)
		g_buttons = down ? (g_buttons | 1) : (g_buttons & ~1);
	if (flags & PTR_FLAGS_BUTTON2)
		g_buttons = down ? (g_buttons | 2) : (g_buttons & ~2);
	if (flags & PTR_FLAGS_BUTTON3)
		g_buttons = down ? (g_buttons | 4) : (g_buttons & ~4);
	int ax = (int)x + sub->monitors[sub->selectedMonitor].left;
	int ay = (int)y + sub->monitors[sub->selectedMonitor].top;
	sub->pointerX = (UINT32)ax;
	sub->pointerY = (UINT32)ay;
	return __banana->input_inject(BANANA_INJECT_MOUSE, ax, ay, g_buttons) == 0;
}

static BOOL banana_input_extended_mouse(rdpShadowSubsystem* sub, rdpShadowClient* client,
                                        UINT16 flags, UINT16 x, UINT16 y)
{
	/* (the 4th and 5th buttons: nothing here has them - the pointer still moves) */
	return banana_input_mouse(sub, client, (UINT16)(flags & PTR_FLAGS_MOVE), x, y);
}

/* the user logged in on the desktop (/proc/session) */
static void session_user(char* out, size_t cap)
{
	snprintf(out, cap, "banana");
	FILE* f = fopen("/proc/session", "r");
	if (!f)
		return;
	char line[64] = { 0 };
	if (fgets(line, sizeof(line), f))
	{
		line[strcspn(line, "\r\n")] = 0;
		if (line[0])
			snprintf(out, cap, "%s", line);
	}
	fclose(f);
}

/* user's password in /etc/shadow: 1 one is set, 0 none (no password asked,
 * as at the desktop's own login), -1 locked or no such user */
static int password_state(const char* user)
{
	FILE* f = fopen("/etc/shadow", "r");
	if (!f)
		return -1;
	char line[512];
	int st = -1;
	size_t ul = strlen(user);
	while (fgets(line, sizeof(line), f))
	{
		if (strncmp(line, user, ul) != 0 || (line[ul] != ':' && line[ul] != '='))
			continue;
		const char* h = line + ul + 1;
		if (h[0] == '!' || h[0] == '*')
			st = -1;
		else if (!strncmp(h, "$pbkdf2-sha256$", 15) || !strncmp(h, "pbkdf2-sha256$", 14))
			st = 1;
		else
			st = 0;
		break;
	}
	fclose(f);
	return st;
}

static int banana_authenticate(WINPR_ATTR_UNUSED rdpShadowSubsystem* sub,
                               WINPR_ATTR_UNUSED rdpShadowClient* client, const char* user,
                               WINPR_ATTR_UNUSED const char* domain, const char* password)
{
	char who[64];
	session_user(who, sizeof(who));
	if (!user || strcasecmp(user, who) != 0)
	{
		WLog_WARN(TAG, "login refused: %s is not the desktop's user (%s)", user ? user : "", who);
		return -1;
	}
	const int st = password_state(who);
	if (st < 0)
	{
		WLog_WARN(TAG, "login refused: %s is locked", who);
		return -1;
	}
	/* (1: the password is the user's) */
	if (st > 0 && __banana->auth(BANANA_AUTH_CHECK, who, password ? password : "", NULL) != 1)
	{
		WLog_WARN(TAG, "login refused: a wrong password for %s", who);
		return -1;
	}
	WLog_INFO(TAG, "%s logged in", who);
	return 1;
}

static UINT32 banana_enum_monitors(MONITOR_DEF* monitors, UINT32 maxMonitors)
{
	int w = 0, h = 0;
	if (maxMonitors < 1 || __banana->screen_size(&w, &h) != 0)
		return 0;
	monitors[0].left = 0;
	monitors[0].top = 0;
	monitors[0].right = w - 1;    /* (FreeRDP's rectangles hold their last pixel) */
	monitors[0].bottom = h - 1;
	monitors[0].flags = 1;
	return 1;
}

/* one frame: the screen read, compared with what the clients have; the
 * changed area copied into the server's surface and sent */
static int banana_grab(bananaShadowSubsystem* s)
{
	rdpShadowServer* server = s->base.server;
	rdpShadowSurface* surface = server->surface;
	if (ArrayList_Count(server->clients) < 1)
		return 1;
	if (__banana->screen_read(0, 0, (int)s->width, (int)s->height, s->frame, (int)s->stride) != 0)
		return 1;    /* (the screen changed size: the next init) */
	RECTANGLE_16 invalid = { 0 };
	/* (what both hold: the surface and this frame) */
	const UINT32 w = MIN(surface->width, s->width);
	const UINT32 h = MIN(surface->height, s->height);
	RECTANGLE_16 all = { 0, 0, (UINT16)w, (UINT16)h };
	EnterCriticalSection(&surface->lock);
	int status = shadow_capture_compare_with_format(surface->data, surface->format,
	                                                surface->scanline, w, h, s->frame, PIXEL_FORMAT_BGRX32,
	                                                s->stride, &invalid);
	LeaveCriticalSection(&surface->lock);
	if (status <= 0)
		return 1;
	EnterCriticalSection(&surface->lock);
	region16_union_rect(&surface->invalidRegion, &surface->invalidRegion, &invalid);
	region16_intersect_rect(&surface->invalidRegion, &surface->invalidRegion, &all);
	BOOL ok = TRUE;
	if (!region16_is_empty(&surface->invalidRegion))
	{
		const RECTANGLE_16* e = region16_extents(&surface->invalidRegion);
		ok = freerdp_image_copy_no_overlap(surface->data, surface->format, surface->scanline,
		                                   e->left, e->top, (UINT32)(e->right - e->left),
		                                   (UINT32)(e->bottom - e->top), s->frame,
		                                   PIXEL_FORMAT_BGRX32, s->stride, e->left, e->top,
		                                   nullptr, FREERDP_FLIP_NONE);
	}
	LeaveCriticalSection(&surface->lock);
	if (!ok)
		return -1;
	shadow_subsystem_frame_update(&s->base);
	if (ArrayList_Count(server->clients) == 1)
	{
		rdpShadowClient* c = (rdpShadowClient*)ArrayList_GetItem(server->clients, 0);
		if (c && c->encoder)
			s->base.captureFrameRate = shadow_encoder_preferred_fps(c->encoder);
	}
	EnterCriticalSection(&surface->lock);
	region16_clear(&surface->invalidRegion);
	LeaveCriticalSection(&surface->lock);
	return 1;
}

static DWORD WINAPI banana_capture_thread(LPVOID arg)
{
	bananaShadowSubsystem* s = (bananaShadowSubsystem*)arg;
	wMessagePipe* pipe = s->base.MsgPipe;
	HANDLE events[] = { s->stopEvent, MessageQueue_Event(pipe->In) };
	s->base.captureFrameRate = 16;
	UINT64 next = GetTickCount64();
	for (;;)
	{
		UINT64 now = GetTickCount64();
		DWORD wait = now >= next ? 0 : (DWORD)(next - now);
		/* (no one connected: nothing to read the screen for - asleep until
		 * a message, as a client's first refresh request, or a second on) */
		const BOOL idle = ArrayList_Count(s->base.server->clients) < 1;
		if (idle)
			wait = 1000;
		WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, wait);
		if (WaitForSingleObject(s->stopEvent, 0) == WAIT_OBJECT_0)
			break;
		if (WaitForSingleObject(MessageQueue_Event(pipe->In), 0) == WAIT_OBJECT_0)
		{
			wMessage msg;
			if (MessageQueue_Peek(pipe->In, &msg, TRUE))
			{
				if (msg.id == WMQ_QUIT)
					break;
				if (msg.id == SHADOW_MSG_IN_REFRESH_REQUEST_ID)
					shadow_subsystem_frame_update(&s->base);
				if (msg.Free)
					msg.Free(&msg);
			}
		}
		if (idle)
		{
			next = GetTickCount64();
			continue;
		}
		if (GetTickCount64() >= next)
		{
			if (banana_grab(s) < 0)
				break;
			UINT32 fps = s->base.captureFrameRate ? s->base.captureFrameRate : 16;
			next += 1000 / fps;
			if (next < GetTickCount64())
				next = GetTickCount64() + 1000 / fps;    /* (behind: no burst to catch up) */
		}
	}
	ExitThread(0);
	return 0;
}

static int banana_init(rdpShadowSubsystem* sub)
{
	bananaShadowSubsystem* s = (bananaShadowSubsystem*)sub;
	if (!BANANA_HAS(__banana, input_inject))
	{
		WLog_ERR(TAG, "this system has no screen_read / input_inject (an older kernel)");
		return -1;
	}
	int w = 0, h = 0;
	if (__banana->screen_size(&w, &h) != 0 || w <= 0 || h <= 0)
	{
		WLog_ERR(TAG, "no screen to share (not root, or no framebuffer)");
		return -1;
	}
	s->width = (UINT32)w;
	s->height = (UINT32)h;
	s->stride = s->width * 4;
	s->frame = calloc(1, (size_t)s->stride * s->height);
	if (!s->frame)
		return -1;
	sub->numMonitors = banana_enum_monitors(sub->monitors, 16);
	MONITOR_DEF* v = &sub->virtualScreen;
	v->left = 0;
	v->top = 0;
	v->right = w - 1;
	v->bottom = h - 1;
	v->flags = 1;
	s->stopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
	return s->stopEvent ? 1 : -1;
}

static int banana_uninit(rdpShadowSubsystem* sub)
{
	bananaShadowSubsystem* s = (bananaShadowSubsystem*)sub;
	if (!s)
		return -1;
	if (s->stopEvent)
	{
		(void)CloseHandle(s->stopEvent);
		s->stopEvent = nullptr;
	}
	free(s->frame);
	s->frame = nullptr;
	return 1;
}

static int banana_start(rdpShadowSubsystem* sub)
{
	bananaShadowSubsystem* s = (bananaShadowSubsystem*)sub;
	s->thread = CreateThread(nullptr, 0, banana_capture_thread, s, 0, nullptr);
	if (!s->thread)
	{
		WLog_ERR(TAG, "could not start the capture thread");
		return -1;
	}
	return 1;
}

static int banana_stop(rdpShadowSubsystem* sub)
{
	bananaShadowSubsystem* s = (bananaShadowSubsystem*)sub;
	if (s->thread)
	{
		(void)SetEvent(s->stopEvent);
		(void)WaitForSingleObject(s->thread, INFINITE);
		(void)CloseHandle(s->thread);
		s->thread = nullptr;
	}
	return 1;
}

static void banana_free(rdpShadowSubsystem* sub)
{
	if (!sub)
		return;
	banana_uninit(sub);
	free(sub);
}

static rdpShadowSubsystem* banana_new(void)
{
	bananaShadowSubsystem* s = (bananaShadowSubsystem*)calloc(1, sizeof(bananaShadowSubsystem));
	if (!s)
		return nullptr;
	s->base.SynchronizeEvent = banana_input_synchronize;
	s->base.KeyboardEvent = banana_input_keyboard;
	s->base.UnicodeKeyboardEvent = banana_input_unicode;
	s->base.MouseEvent = banana_input_mouse;
	s->base.ExtendedMouseEvent = banana_input_extended_mouse;
	s->base.Authenticate = banana_authenticate;
	return &s->base;
}

const char* ShadowSubsystemName(void)
{
	return "Banana";
}

int ShadowSubsystemEntry(RDP_SHADOW_ENTRY_POINTS* pEntryPoints)
{
	pEntryPoints->New = banana_new;
	pEntryPoints->Free = banana_free;
	pEntryPoints->Init = banana_init;
	pEntryPoints->Uninit = banana_uninit;
	pEntryPoints->Start = banana_start;
	pEntryPoints->Stop = banana_stop;
	pEntryPoints->EnumMonitors = banana_enum_monitors;
	return 1;
}
