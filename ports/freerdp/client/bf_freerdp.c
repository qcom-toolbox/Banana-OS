/* SPDX-License-Identifier: Apache-2.0 */
/*
 * rdp: FreeRDP's client for Banana OS (ports/freerdp) - a window onto
 * another computer's Remote Desktop.
 *
 *     rdp [-u user] [-d domain] host[:port]      (as Banana OS's rdp had)
 *     rdp /v:host /u:user ...                     (any FreeRDP option)
 *
 * The screen is FreeRDP's own (gdi: every codec FreeRDP has), copied into a
 * desktop window as it changes; the keys go as scancodes (win_raw_keys),
 * the mouse and its wheel as they come. The password, a certificate never
 * seen before or changed are asked in the terminal (FreeRDP's own prompts).
 */
#include <banana.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pwd.h>
#include <unistd.h>

#include <freerdp/freerdp.h>
#include <freerdp/constants.h>
#include <freerdp/gdi/gdi.h>
#include <freerdp/client.h>
#include <freerdp/client/cmdline.h>
#include <freerdp/client/channels.h>
#include <freerdp/channels/channels.h>
#include <freerdp/input.h>
#include <freerdp/log.h>
#include <freerdp/version.h>
#include <freerdp/utils/helpers.h>
#include <freerdp/utils/passphrase.h>
#include <winpr/crt.h>
#include <winpr/synch.h>

#define TAG CLIENT_TAG("banana")

typedef struct
{
	rdpClientContext common;
	int win;                         /* the window, -1 none yet */
	int ww, wh;                      /* its size */
	int buttons;
	BOOL closed;
} bfContext;

/* the window: as big as the remote desktop (made at the first paint, once
 * the server said its size) */
static BOOL bf_window(bfContext* bf)
{
	rdpSettings* s = bf->common.context.settings;
	int w = (int)freerdp_settings_get_uint32(s, FreeRDP_DesktopWidth);
	int h = (int)freerdp_settings_get_uint32(s, FreeRDP_DesktopHeight);
	if (bf->win >= 0)
		return TRUE;
	char title[300];
	snprintf(title, sizeof(title), "%s - Remote Desktop",
	         freerdp_settings_get_string(s, FreeRDP_ServerHostname));
	bf->win = __banana->win_open(title, w, h);
	if (bf->win < 0)
	{
		fprintf(stderr, "rdp: could not open a window (is the desktop running? `startx`)\n");
		return FALSE;
	}
	__banana->win_size(bf->win, &bf->ww, &bf->wh);
	__banana->win_raw_keys(bf->win, 1);
	if (BANANA_HAS(__banana, win_wheel))
		__banana->win_wheel(bf->win);
	return TRUE;
}

/* x, y, w, h of the remote screen into the window */
static void bf_copy(bfContext* bf, int x, int y, int w, int h)
{
	rdpGdi* gdi = bf->common.context.gdi;
	if (!gdi || bf->win < 0)
		return;
	unsigned int* px = __banana->win_pixels(bf->win);
	if (!px)
		return;
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > bf->ww) w = bf->ww - x;
	if (y + h > bf->wh) h = bf->wh - y;
	if (x + w > (int)gdi->width) w = (int)gdi->width - x;
	if (y + h > (int)gdi->height) h = (int)gdi->height - y;
	if (w <= 0 || h <= 0)
		return;
	for (int r = 0; r < h; r++)
		memcpy(px + (size_t)(y + r) * (size_t)bf->ww + x,
		       gdi->primary_buffer + (size_t)(y + r) * gdi->stride + (size_t)x * 4, (size_t)w * 4);
}

static BOOL bf_begin_paint(rdpContext* context)
{
	rdpGdi* gdi = context->gdi;
	gdi->primary->hdc->hwnd->invalid->null = TRUE;
	return TRUE;
}

static BOOL bf_end_paint(rdpContext* context)
{
	bfContext* bf = (bfContext*)context;
	rdpGdi* gdi = context->gdi;
	HGDI_WND hwnd = gdi->primary->hdc->hwnd;
	if (hwnd->invalid->null)
		return TRUE;
	if (!bf_window(bf))
		return FALSE;
	bf_copy(bf, hwnd->invalid->x, hwnd->invalid->y, hwnd->invalid->w, hwnd->invalid->h);
	__banana->win_update(bf->win);
	return TRUE;
}

static BOOL bf_desktop_resize(rdpContext* context)
{
	rdpSettings* s = context->settings;
	return gdi_resize(context->gdi, freerdp_settings_get_uint32(s, FreeRDP_DesktopWidth),
	                  freerdp_settings_get_uint32(s, FreeRDP_DesktopHeight));
}

static BOOL bf_pre_connect(freerdp* instance)
{
	rdpSettings* s = instance->context->settings;
	if (!freerdp_settings_set_uint32(s, FreeRDP_OsMajorType, OSMAJORTYPE_UNIX) ||
	    !freerdp_settings_set_uint32(s, FreeRDP_OsMinorType, OSMINORTYPE_UNSPECIFIED))
		return FALSE;
	if (PubSub_SubscribeChannelConnected(instance->context->pubSub,
	                                     freerdp_client_OnChannelConnectedEventHandler) < 0 ||
	    PubSub_SubscribeChannelDisconnected(instance->context->pubSub,
	                                        freerdp_client_OnChannelDisconnectedEventHandler) < 0)
		return FALSE;
	return TRUE;
}

static BOOL bf_post_connect(freerdp* instance)
{
	/* (0x00RRGGBB pixels: BGRX in memory, as the window's) */
	if (!gdi_init(instance, PIXEL_FORMAT_BGRX32))
		return FALSE;
	rdpUpdate* u = instance->context->update;
	u->BeginPaint = bf_begin_paint;
	u->EndPaint = bf_end_paint;
	u->DesktopResize = bf_desktop_resize;
	return TRUE;
}

static void bf_post_disconnect(freerdp* instance)
{
	if (!instance || !instance->context)
		return;
	PubSub_UnsubscribeChannelConnected(instance->context->pubSub,
	                                   freerdp_client_OnChannelConnectedEventHandler);
	PubSub_UnsubscribeChannelDisconnected(instance->context->pubSub,
	                                      freerdp_client_OnChannelDisconnectedEventHandler);
	gdi_free(instance);
}

/* the window's events to the server */
static void bf_events(bfContext* bf)
{
	rdpInput* in = bf->common.context.input;
	banana_event_t ev;
	if (bf->win < 0)
		return;
	while (__banana->win_event(bf->win, &ev))
	{
		switch (ev.type)
		{
			case BANANA_EV_SCANCODE:
			{
				UINT16 fl = ev.x ? KBD_FLAGS_DOWN : KBD_FLAGS_RELEASE;
				if (ev.key & 0x100)
					fl |= KBD_FLAGS_EXTENDED;
				(void)freerdp_input_send_keyboard_event(in, fl, (UINT8)(ev.key & 0x7F));
				break;
			}
			case BANANA_EV_MOUSE_MOVE:
				(void)freerdp_input_send_mouse_event(in, PTR_FLAGS_MOVE, (UINT16)ev.x, (UINT16)ev.y);
				break;
			case BANANA_EV_MOUSE_DOWN:
			case BANANA_EV_MOUSE_UP:
			{
				UINT16 b = ev.key == 2 ? PTR_FLAGS_BUTTON2 : ev.key == 3 ? PTR_FLAGS_BUTTON3
				                                                         : PTR_FLAGS_BUTTON1;
				if (ev.type == BANANA_EV_MOUSE_DOWN)
					b |= PTR_FLAGS_DOWN;
				(void)freerdp_input_send_mouse_event(in, b, (UINT16)ev.x, (UINT16)ev.y);
				break;
			}
			case BANANA_EV_WHEEL:
			{
				/* (+ toward the user: down - RDP's negative) */
				int n = ev.y;
				for (int k = 0; k < (n < 0 ? -n : n); k++)
					(void)freerdp_input_send_mouse_event(
					    in, n > 0 ? (PTR_FLAGS_WHEEL | PTR_FLAGS_WHEEL_NEGATIVE | 0x88)
					              : (PTR_FLAGS_WHEEL | 0x78),
					    0, 0);
				break;
			}
			case BANANA_EV_FOCUS:
				if (ev.x)
					(void)freerdp_input_send_focus_in_event(in, 0);
				break;
			case BANANA_EV_CLOSE:
				bf->closed = TRUE;
				break;
			default:
				break;
		}
	}
}

static int bf_run(freerdp* instance)
{
	bfContext* bf = (bfContext*)instance->context;
	if (!freerdp_connect(instance))
	{
		UINT32 e = freerdp_get_last_error(instance->context);
		fprintf(stderr, "rdp: could not connect: %s\n", freerdp_get_last_error_string(e));
		return 1;
	}
	if (!bf_window(bf))
	{
		freerdp_disconnect(instance);
		return 1;
	}
	bf_copy(bf, 0, 0, bf->ww, bf->wh);
	__banana->win_update(bf->win);
	while (!freerdp_shall_disconnect_context(instance->context) && !bf->closed)
	{
		HANDLE h[MAXIMUM_WAIT_OBJECTS] = { 0 };
		DWORD n = freerdp_get_event_handles(instance->context, h, ARRAYSIZE(h));
		if (!n)
			break;
		/* (the window's events: looked at every 10 ms at the longest) */
		DWORD st = WaitForMultipleObjects(n, h, FALSE, 10);
		if (st == WAIT_FAILED)
			break;
		if (!freerdp_check_event_handles(instance->context))
		{
			if (freerdp_get_last_error(instance->context) == FREERDP_ERROR_SUCCESS)
				fprintf(stderr, "rdp: the connection broke\n");
			break;
		}
		bf_events(bf);
	}
	freerdp_disconnect(instance);
	if (bf->win >= 0)
		__banana->win_close(bf->win);
	return 0;
}

static BOOL bf_client_new(freerdp* instance, rdpContext* context)
{
	bfContext* bf = (bfContext*)context;
	bf->win = -1;
	instance->PreConnect = bf_pre_connect;
	instance->PostConnect = bf_post_connect;
	instance->PostDisconnect = bf_post_disconnect;
	/* (FreeRDP's terminal prompts: the password, an unknown or changed
	 * certificate, why a logon failed) */
	instance->AuthenticateEx = client_cli_authenticate_ex;
	instance->VerifyCertificateEx = client_cli_verify_certificate_ex;
	instance->VerifyChangedCertificateEx = client_cli_verify_changed_certificate_ex;
	instance->LogonErrorInfo = client_cli_logon_error_info;
	return TRUE;
}

static void bf_client_free(WINPR_ATTR_UNUSED freerdp* instance, WINPR_ATTR_UNUSED rdpContext* context)
{
}

static int g_foreground;

/* (in the background: nothing more asked - the password was) */
static BOOL bf_no_prompt(WINPR_ATTR_UNUSED freerdp* instance, WINPR_ATTR_UNUSED char** username,
                         WINPR_ATTR_UNUSED char** password, WINPR_ATTR_UNUSED char** domain,
                         WINPR_ATTR_UNUSED rdp_auth_reason reason)
{
	return TRUE;
}

static DWORD bf_changed_cert(WINPR_ATTR_UNUSED freerdp* instance, const char* host, UINT16 port,
                             WINPR_ATTR_UNUSED const char* common_name,
                             WINPR_ATTR_UNUSED const char* subject, WINPR_ATTR_UNUSED const char* issuer,
                             const char* fingerprint, WINPR_ATTR_UNUSED const char* old_subject,
                             WINPR_ATTR_UNUSED const char* old_issuer,
                             WINPR_ATTR_UNUSED const char* old_fingerprint,
                             WINPR_ATTR_UNUSED DWORD flags)
{
	fprintf(stderr,
	        "rdp: %s:%u has another certificate than last time (%s) - refused; `rdp -F` asks\n",
	        host, port, fingerprint ? fingerprint : "?");
	return 0;
}

static int bf_entry(RDP_CLIENT_ENTRY_POINTS* ep)
{
	ZeroMemory(ep, sizeof(*ep));
	ep->Version = RDP_CLIENT_INTERFACE_VERSION;
	ep->Size = sizeof(RDP_CLIENT_ENTRY_POINTS_V1);
	ep->ContextSize = sizeof(bfContext);
	ep->ClientNew = bf_client_new;
	ep->ClientFree = bf_client_free;
	return 0;
}

static void usage(void)
{
	fputs("usage: rdp [-F] [-u user] [-d domain] host[:port]\n"
	      "       rdp /v:host[:port] [/u:user] ... (FreeRDP's options: rdp /help)\n"
	      "       connect to a Remote Desktop server (default port 3389) in a window on\n"
	      "       the desktop - run `startx` first. The password is asked next, not shown;\n"
	      "       then it goes on in the background (-F: in front, FreeRDP's prompts).\n",
	      stderr);
}

int main(int argc, char* argv[])
{
	(void)setenv("WLOG_LEVEL", "ERROR", 0);
	/* Banana OS's short form, made FreeRDP's */
	char** av = calloc((size_t)argc + 4, sizeof(char*));
	int ac = 0;
	if (!av)
		return 1;
	av[ac++] = argv[0];
	if (argc < 2)
	{
		usage();
		return 2;
	}
	/* (-u, -d and host[:port] made FreeRDP's /u:, /d:, /v:; FreeRDP's own
	 * options as they are; no user given: the one running rdp) */
	int has_user = 0;
	for (int i = 1; i < argc; i++)
	{
		char* a = argv[i];
		if (a[0] == '/' || a[0] == '+')
		{
			if (!strncmp(a, "/u:", 3))
				has_user = 1;
			av[ac++] = a;
		}
		else if ((!strcmp(a, "-u") || !strcmp(a, "-d")) && i + 1 < argc)
		{
			size_t n = strlen(argv[i + 1]) + 4;
			char* v = malloc(n);
			if (!v)
				return 1;
			snprintf(v, n, "/%c:%s", a[1], argv[++i]);
			has_user |= a[1] == 'u';
			av[ac++] = v;
		}
		else if (!strcmp(a, "-F"))
			g_foreground = 1;
		else if (!strcmp(a, "-h") || !strcmp(a, "--help"))
		{
			usage();
			return 0;
		}
		else if (a[0] != '-')
		{
			size_t n = strlen(a) + 4;
			char* v = malloc(n);
			if (!v)
				return 1;
			snprintf(v, n, "/v:%s", a);
			av[ac++] = v;
		}
		else
		{
			usage();
			return 2;
		}
	}
	if (!has_user)
	{
		const struct passwd* pw = getpwuid(getuid());
		if (pw && pw->pw_name)
		{
			size_t n = strlen(pw->pw_name) + 4;
			char* v = malloc(n);
			if (!v)
				return 1;
			snprintf(v, n, "/u:%s", pw->pw_name);
			av[ac++] = v;
		}
	}
	if (!freerdp_setApplicationDetails("Banana OS", "rdp", FREERDP_VERSION_MAJOR))
		return 1;
	RDP_CLIENT_ENTRY_POINTS ep;
	bf_entry(&ep);
	rdpContext* context = freerdp_client_context_new(&ep);
	if (!context)
		return 1;
	int rc = freerdp_client_settings_parse_command_line(context->settings, ac, av, FALSE);
	if (rc)
	{
		rc = freerdp_client_settings_command_line_status_print(context->settings, rc, ac, av);
		freerdp_client_context_free(context);
		return rc;
	}
	rdpSettings* st = context->settings;
	/* (no domain given: none - not asked) */
	if (!freerdp_settings_get_string(st, FreeRDP_Domain) &&
	    !freerdp_settings_set_string(st, FreeRDP_Domain, ""))
		return 1;
	if (!g_foreground)
	{
		/* as Banana OS's rdp always did: the password asked here, then the
		 * session goes on in the background while its window is open (no
		 * more prompts then: a certificate seen before that changed is
		 * refused - `rdp -F` asks) */
		if (!freerdp_settings_get_string(st, FreeRDP_Password) &&
		    !freerdp_settings_get_bool(st, FreeRDP_CredentialsFromStdin))
		{
			char pw[512] = { 0 };
			if (!freerdp_passphrase_read(context, "Password (empty for none): ", pw, sizeof(pw), FALSE))
				return 1;
			BOOL ok = freerdp_settings_set_string(st, FreeRDP_Password, pw);
			memset(pw, 0, sizeof(pw));
			if (!ok)
				return 1;
		}
		context->instance->AuthenticateEx = bf_no_prompt;
		context->instance->VerifyChangedCertificateEx = bf_changed_cert;
		if (freerdp_settings_get_bool(st, FreeRDP_AutoAcceptCertificate) == FALSE &&
		    !freerdp_settings_get_bool(st, FreeRDP_IgnoreCertificate))
			(void)freerdp_settings_set_bool(st, FreeRDP_AutoAcceptCertificate, TRUE);  /* (trust on first use) */
		const pid_t pid = fork();
		if (pid < 0)
			return 1;
		if (pid > 0)
		{
			printf("rdp: connecting to %s (in the background: its window, when it opens)\n",
			       freerdp_settings_get_string(st, FreeRDP_ServerHostname));
			return 0;
		}
	}
	freerdp_client_start(context);
	rc = bf_run(context->instance);
	freerdp_client_stop(context);
	freerdp_client_context_free(context);
	return rc;
}
