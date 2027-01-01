/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The notification on the screen: drawn and clicked by the desktop
 * (the notifications themselves: gui/notification.c). */
#include "notification.h"
#include "kstring.h"
#include "gfx.h"
#include "i18n.h"
#include "theme.h"
#include "winframe.h"

/* Toast geometry: bottom-right, above the taskbar. Shared by drawing/hit testing. */
#define TOAST_W 260
#define TOAST_H 64
#define TOAST_MARGIN 12

static int get_toast_rect(const fb_info_t* fi, int* x, int* y, int* w, int* h) {
    if (fi->width < TOAST_W || fi->height < WIN_TASKBAR + TOAST_H) return 0;
    *w = TOAST_W;
    *h = TOAST_H;
    *x = (int)fi->width - TOAST_W - TOAST_MARGIN;
    *y = (int)fi->height - WIN_TASKBAR - TOAST_H - TOAST_MARGIN;
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
    return 1;
}

void notify_draw_toast(const fb_info_t* fi) {
    if (!fi || !notify_has_active_toast()) return;
    notify_item_t toast;
    uint32_t rem = 0;
    if (!notify_get_active_toast(&toast, &rem)) return;

    int tx, ty, tw, th;
    if (!get_toast_rect(fi, &tx, &ty, &tw, &th)) return;

    /* the card: floating, rounded, a hairline edge */
    gfx_soft_shadow(tx, ty, tw, th, 10, 14, 4, 120);
    gfx_round_frame(tx, ty, tw, th, 10, TC(0x00222A36u), TC(0x003E4757u));

    /* Progress/timer bar at top */
    int prog_w = (int)((uint64_t)(tw - 4) * rem / NOTIFY_TOAST_DURATION_MS);
    if (prog_w > tw - 4) prog_w = tw - 4;
    if (prog_w < 0) prog_w = 0;
    gfx_fill_rect(tx + 10, ty + th - 4, prog_w * (tw - 20) / (tw > 4 ? tw - 4 : 1), 2, TC(0x0068A8F0u));

    /* Close 'x' icon at top right */
    gfx_draw_text(tx + tw - 16, ty + 6, "x", TC(0x009AA6B6u), TC(0x00222A36u));

    /* App header & title */
    char hdr[64];
    ksnprintf(hdr, sizeof(hdr), "%s: %s", toast.app, toast.title);
    if (strlen(hdr) > 28) {
        hdr[25] = '.'; hdr[26] = '.'; hdr[27] = '.'; hdr[28] = 0;
    }
    gfx_draw_text(tx + 10, ty + 8, hdr, TC(0x00FFFFFFu), TC(0x00222A36u));

    /* Body text */
    char body[64];
    kstrlcpy(body, toast.body, sizeof(body));
    if (strlen(body) > 30) {
        body[27] = '.'; body[28] = '.'; body[29] = '.'; body[30] = 0;
    }
    gfx_draw_text(tx + 10, ty + 26, body, TC(0x00C2CCD8u), TC(0x00222A36u));

    /* Action prompt if action_id >= 0 */
    if (toast.action_id >= 0) {
        gfx_draw_text(tx + 10, ty + 44, _("[Click to open]"), TC(0x0068A8F0u), TC(0x00222A36u));
    }
}

int notify_click(const fb_info_t* fi, int mx, int my) {
    if (!fi || !notify_has_active_toast()) return 0;
    int tx, ty, tw, th;
    if (!get_toast_rect(fi, &tx, &ty, &tw, &th)) return 0;

    if (mx >= tx && mx < tx + tw && my >= ty && my < ty + th) {
        /* Check if clicked on 'x' */
        if (mx >= tx + tw - 24 && my <= ty + 20) {
            notify_dismiss_toast();
            return 1;
        }
        /* Clicked on toast body */
        notify_item_t toast;
        if (notify_get_active_toast(&toast, NULL)) {
            uint32_t tid = toast.id;
            notify_dismiss_toast();
            notify_trigger_action(tid);
            return 1;
        }
    }
    return 0;
}
