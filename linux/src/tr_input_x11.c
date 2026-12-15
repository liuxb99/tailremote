#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/*
 * X11 input backend (R2 prototype, Agent D).
 * 對齊 tr_input_* 介面: mouse_move/button/wheel/key/release_all（normalized 0..1 座標）。
 * 實作: XTestFakeMotionEvent / XTestFakeButtonEvent / XTestFakeKeyEvent。
 * 鍵碼: DOM code -> evdev（共用 tr_input_dom_to_evdev）-> XKB keycode = evdev+8。
 * mods 處理與 Wayland 版對齊（compute_mods 語意原版在 keyboard.c 靜態函式，
 * 本原型以「按下非修飾鍵時同步修飾鍵」近似，標 PARTIAL 詳 REPORT-R2）。
 * set_idle_inhibit: X11 no-op（無 hypridle 概念）。Wheel: X button 4(up)/5(down)。
 * 安全注意: XTest 在 X11 無授權模型，任何本機 X client 皆可注入（見 REPORT-R2 P2 風險）。
 */
#include "tr_input_wayland_internal.h"
#include "tr_backend_select.h"

#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <math.h>

typedef struct tr_input_x11 {
    Display *dpy;
    int screen;
    char target[64];
    int rx, ry, rw, rh;         /* target rect（root 相對像素） */
    uint32_t held_buttons;      /* DOM button index bitmask（0..4） */
    bool pressed_xkey[256];     /* X keycode 8..255 下標 */
    bool mods_track[4];        /* SHIFT/CTRL/ALT/META 同步狀態（per-instance） */
} tr_input_x11_t;

static const unsigned int k_dom_to_xbutton[5] = { 1, 2, 3, 8, 9 }; /* L,M,R,Side,Extra; 4/5=wheel */

static void x11_refresh_rect(tr_input_x11_t *x) {
    if (!x->dpy) return;
    tr_capture_x11_resolve_rect(x->dpy, x->target[0] ? x->target : NULL, &x->rx, &x->ry, &x->rw, &x->rh);
    if (x->rw <= 0) x->rw = DisplayWidth(x->dpy, x->screen);
    if (x->rh <= 0) x->rh = DisplayHeight(x->dpy, x->screen);
}

void *tr_x11input_create(const char *display_id) {
    tr_input_x11_t *x = (tr_input_x11_t *)calloc(1, sizeof(*x));
    if (!x) return NULL;
    XInitThreads(); /* 與 capture 執行緒共用 Xlib 需先啟用執行緒安全 */
    x->dpy = XOpenDisplay(NULL);
    if (!x->dpy) { free(x); return NULL; }
    int ev_base = 0, err_base = 0, ev = 0, err = 0;
    if (!XTestQueryExtension(x->dpy, &ev_base, &err_base, &ev, &err)) {
        fprintf(stderr, "[x11-input] XTEST extension unavailable\n");
        XCloseDisplay(x->dpy); free(x); return NULL;
    }
    x->screen = DefaultScreen(x->dpy);
    if (display_id && display_id[0]) snprintf(x->target, sizeof(x->target), "%s", display_id);
    x11_refresh_rect(x);
    return x;
}

void tr_x11input_destroy(void *impl) {
    tr_input_x11_t *x = (tr_input_x11_t *)impl;
    if (!x) return;
    tr_x11input_release_all(x);
    if (x->dpy) XCloseDisplay(x->dpy);
    free(x);
}

void tr_x11input_set_output(void *impl, const char *display_id) {
    tr_input_x11_t *x = (tr_input_x11_t *)impl;
    if (!x) return;
    if (display_id && display_id[0]) snprintf(x->target, sizeof(x->target), "%s", display_id);
    else x->target[0] = '\0';
    x11_refresh_rect(x);
}

void tr_x11input_mouse_move(void *impl, double norm_x, double norm_y) {
    tr_input_x11_t *x = (tr_input_x11_t *)impl;
    if (!x || !x->dpy) return;
    if (!isfinite(norm_x)) norm_x = 0.0;
    if (!isfinite(norm_y)) norm_y = 0.0;
    if (norm_x < 0) norm_x = 0;
    if (norm_x > 1) norm_x = 1;
    if (norm_y < 0) norm_y = 0;
    if (norm_y > 1) norm_y = 1;
    int px = x->rx + (int)(norm_x * (double)(x->rw - 1) + 0.5);
    int py = x->ry + (int)(norm_y * (double)(x->rh - 1) + 0.5);
    XTestFakeMotionEvent(x->dpy, x->screen, px, py, CurrentTime);
    XFlush(x->dpy);
}

void tr_x11input_mouse_button(void *impl, uint32_t button_index, bool down) {
    tr_input_x11_t *x = (tr_input_x11_t *)impl;
    if (!x || !x->dpy || button_index > 4u) return;
    if (down) x->held_buttons |= (1u << button_index);
    else x->held_buttons &= ~(1u << button_index);
    XTestFakeButtonEvent(x->dpy, k_dom_to_xbutton[button_index], down ? True : False, CurrentTime);
    XFlush(x->dpy);
}

static void x11_wheel_click(tr_input_x11_t *x, unsigned int button) {
    XTestFakeButtonEvent(x->dpy, button, True, CurrentTime);
    XTestFakeButtonEvent(x->dpy, button, False, CurrentTime);
}

void tr_x11input_mouse_wheel(void *impl, double dx, double dy) {
    tr_input_x11_t *x = (tr_input_x11_t *)impl;
    if (!x || !x->dpy) return;
    int ticks_y = 0, ticks_x = 0;
    if (isfinite(dy) && dy != 0) { ticks_y = (int)lround(fabs(dy)); if (ticks_y == 0) ticks_y = 1; if (ticks_y > 10) ticks_y = 10; }
    if (isfinite(dx) && dx != 0) { ticks_x = (int)lround(fabs(dx)); if (ticks_x == 0) ticks_x = 1; if (ticks_x > 10) ticks_x = 10; }
    unsigned int by = (dy > 0) ? 5u : 4u;                 /*button5=down, 4=up*/
    unsigned int bx = (dx > 0) ? 7u : 6u;                 /*button7=right, 6=left*/
    for (int i = 0; i < ticks_y; i++) x11_wheel_click(x, by);
    for (int i = 0; i < ticks_x; i++) x11_wheel_click(x, bx);
    XFlush(x->dpy);
}

/* 修飾鍵 keycode(evdev): LCtrl29 LShift42 RShift54 LAlt56 RCtrl97 RAlt100 LMeta125 RMeta126；
 * mods bits 對齊 tr_input.h: SHIFT=1 CTRL=2 ALT=4 META=8 */
static const uint32_t k_mod_evdev[4] = { 42u, 29u, 56u, 125u };
void tr_x11input_key(void *impl, const char *dom_code, bool down, uint8_t mods) {
    tr_input_x11_t *x = (tr_input_x11_t *)impl;
    if (!x || !x->dpy || !dom_code) return;
    uint32_t evdev = tr_input_dom_to_evdev(dom_code);
    if (evdev == 0 || evdev > 247u) return;
    uint32_t xkey = evdev + 8u; /* XKB: evdev+8 */
    bool is_mod_key = false;
    for (int i = 0; i < 4; i++) if (k_mod_evdev[i] == evdev) is_mod_key = true;

    /* 同步 mods（非修飾鍵事件時）: 對齊 Wayland 版「mods 參數驅動修飾狀態」語意 */
    if (!is_mod_key) {
        for (int i = 0; i < 4; i++) {
            bool want = (mods & (uint8_t)(1u << i)) != 0;
            if (want != x->mods_track[i]) {
                x->mods_track[i] = want;
                uint32_t mk = k_mod_evdev[i] + 8u;
                XTestFakeKeyEvent(x->dpy, mk, want ? True : False, CurrentTime);
                if (mk < 256u) x->pressed_xkey[mk] = want;
            }
        }
    }
    XTestFakeKeyEvent(x->dpy, xkey, down ? True : False, CurrentTime);
    if (xkey < 256u) x->pressed_xkey[xkey] = down;
    if (is_mod_key) {
        for (int i = 0; i < 4; i++) if (k_mod_evdev[i] == evdev) x->mods_track[i] = down;
    }
    XFlush(x->dpy);
}

void tr_x11input_release_all(void *impl) {
    tr_input_x11_t *x = (tr_input_x11_t *)impl;
    if (!x || !x->dpy) return;
    for (uint32_t i = 0; i <= 4u; i++) {
        if (x->held_buttons & (1u << i))
            XTestFakeButtonEvent(x->dpy, k_dom_to_xbutton[i], False, CurrentTime);
    }
    x->held_buttons = 0;
    for (int k = 8; k < 256; k++) {
        if (x->pressed_xkey[k]) XTestFakeKeyEvent(x->dpy, (unsigned)k, False, CurrentTime);
    }
    memset(x->pressed_xkey, 0, sizeof(x->pressed_xkey));
    memset(x->mods_track, 0, sizeof(x->mods_track));
    XFlush(x->dpy);
}
