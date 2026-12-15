#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/*
 * X11 capture backend (R2 prototype, Agent D).
 * 介面對齊上游 tr_capture_t: 產出 tr_frame_t{is_dmabuf=false, shm_data=XRGB/ARGB8888}，
 * 可直接餵既有 encoder: NVENC(E1, SHM-only 合規) / VA-API-SHM(E5, CPU RGB->NV12 續用)。
 * DMA-BUF 路徑不適用 X11（X11 無 dmabuf 擷取），disable_dmabuf 為 no-op。
 * 顯示枚舉: Xrandr 優先，無則 root window 單顯示（對應 hyprctl monitors 的替代）。
 * 虛擬顯示: X11 無法建立，ensure_headless 回 -1（Xvfb/嵌套 X server 需先存在）。
 */
#include "tr_capture_internal.h"
#include "tr_backend_select.h"

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/XShm.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>
#include <unistd.h>

#define TR_DRM_XRGB8888 ((uint32_t)'X' | ((uint32_t)'R' << 8) | ((uint32_t)'2' << 16) | ((uint32_t)'4' << 24))
#define TR_DRM_XBGR8888 ((uint32_t)'X' | ((uint32_t)'B' << 8) | ((uint32_t)'2' << 16) | ((uint32_t)'4' << 24))
#define TR_DRM_ARGB8888 ((uint32_t)'A' | ((uint32_t)'R' << 8) | ((uint32_t)'2' << 16) | ((uint32_t)'4' << 24))
#define TR_DRM_ABGR8888 ((uint32_t)'A' | ((uint32_t)'B' << 8) | ((uint32_t)'2' << 16) | ((uint32_t)'4' << 24))

typedef struct tr_capture_x11 {
    char display_id[64];
    int target_fps;
    tr_frame_cb on_frame;
    tr_cursor_cb on_cursor; /* 保留但不回呼: X11 GetImage 不含游標（等價 show_cursor=false） */
    void *userdata;
    pthread_t thread;
    bool started;
    atomic_bool stop_req;
    atomic_bool settle_req;
    atomic_bool show_cursor;
} tr_capture_x11_t;

/* --- display_id -> root-relative rect（capture 與 input 共用，非 static） --- */
bool tr_capture_x11_resolve_rect(Display *dpy, const char *display_id,
                                 int *rx, int *ry, int *rw, int *rh) {
    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    *rx = 0; *ry = 0;
    *rw = DisplayWidth(dpy, screen);
    *rh = DisplayHeight(dpy, screen);
    int rr_major = 0, rr_minor = 0;
    if (!XRRQueryExtension(dpy, &rr_major, &rr_minor)) return true;
    XRRScreenResources *res = XRRGetScreenResources(dpy, root);
    if (!res) return true;
    RROutput primary = XRRGetOutputPrimary(dpy, root);
    bool found = false;
    for (int i = 0; i < res->noutput && !found; i++) {
        RROutput out = res->outputs[i];
        if (display_id && display_id[0] && strcmp(display_id, "TAILREMOTE") == 0) continue;
        XRROutputInfo *info = XRRGetOutputInfo(dpy, res, out);
        if (!info) continue;
        bool conn = (info->connection == RR_Connected);
        bool name_match = display_id && display_id[0] && info->name &&
            strlen(info->name) < 64 && strcmp(info->name, display_id) == 0;
        bool want = conn && ((!display_id || !display_id[0]) ? (out == primary && primary != None) : name_match);
        if (want && info->crtc != None) {
            XRRCrtcInfo *crtc = XRRGetCrtcInfo(dpy, res, info->crtc);
            if (crtc && crtc->width > 0 && crtc->height > 0) {
                *rx = crtc->x; *ry = crtc->y; *rw = (int)crtc->width; *rh = (int)crtc->height;
                found = true;
            }
            if (crtc) XRRFreeCrtcInfo(crtc);
        }
        XRRFreeOutputInfo(info);
    }
    if (!found && (!display_id || !display_id[0])) {
        /* 無 primary CRTC 資訊時退回第一個 connected output */
        for (int i = 0; i < res->noutput && !found; i++) {
            XRROutputInfo *info = XRRGetOutputInfo(dpy, res, res->outputs[i]);
            if (!info) continue;
            if (info->connection == RR_Connected && info->crtc != None) {
                XRRCrtcInfo *crtc = XRRGetCrtcInfo(dpy, res, info->crtc);
                if (crtc && crtc->width > 0 && crtc->height > 0) {
                    *rx = crtc->x; *ry = crtc->y; *rw = (int)crtc->width; *rh = (int)crtc->height;
                    found = true;
                }
                if (crtc) XRRFreeCrtcInfo(crtc);
            }
            XRRFreeOutputInfo(info);
        }
    }
    XRRFreeScreenResources(res);
    return true;
}

static uint32_t ximage_to_drm_format(XImage *img) {
    bool alpha = (img->red_mask && img->green_mask && img->blue_mask &&
                  (img->red_mask | img->green_mask | img->blue_mask) != 0xffffffUL &&
                  img->depth == 32);
    /* 以 R mask 位置判斷 RGB/BGR；alpha 以 depth32+mask 覆蓋近似（Xvfb 24bpp 走 XRGB） */
    if (img->red_mask == 0xff0000UL) return alpha ? TR_DRM_ARGB8888 : TR_DRM_XRGB8888;
    if (img->red_mask == 0x0000ffUL) return alpha ? TR_DRM_ABGR8888 : TR_DRM_XBGR8888;
    return TR_DRM_XRGB8888;
}

static int64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000);
}

static void *x11_thread_main(void *arg) {
    tr_capture_x11_t *x = (tr_capture_x11_t *)arg;
    XInitThreads();
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "[x11-cap] XOpenDisplay failed (DISPLAY=%s)\n", getenv("DISPLAY") ? getenv("DISPLAY") : "<unset>"); return NULL; }
    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    int rx, ry, rw, rh;
    tr_capture_x11_resolve_rect(dpy, x->display_id, &rx, &ry, &rw, &rh);
    if (rw <= 0 || rh <= 0) { XCloseDisplay(dpy); return NULL; }

    int damage_base = 0, damage_err = 0;
    bool has_damage = XDamageQueryExtension(dpy, &damage_base, &damage_err) != 0;
    Damage damage = None;
    if (has_damage) damage = XDamageCreate(dpy, root, XDamageReportRawRectangles);

    bool has_shm = XShmQueryExtension(dpy) != 0;
    XImage *image = NULL;
    XShmSegmentInfo shm_info;
    memset(&shm_info, 0, sizeof(shm_info));
    shm_info.shmid = -1;
    if (has_shm) {
        image = XShmCreateImage(dpy, DefaultVisual(dpy, screen), DefaultDepth(dpy, screen),
                                  ZPixmap, NULL, &shm_info, (unsigned)rw, (unsigned)rh);
        if (image) {
            size_t sz = (size_t)image->bytes_per_line * (size_t)rh;
            shm_info.shmid = shmget(IPC_PRIVATE, sz, IPC_CREAT | 0600);
            if (shm_info.shmid < 0) {
                fprintf(stderr, "[x11-cap] shmget(%zu) failed errno=%d; fallback XGetImage\n", sz, errno);
                has_shm = false;
            }
            if (shm_info.shmid >= 0) {
                shm_info.shmaddr = (char *)shmat(shm_info.shmid, NULL, 0);
                image->data = shm_info.shmaddr;
                shm_info.readOnly = False;
                if (XShmAttach(dpy, &shm_info) == 0) has_shm = false;
            }
            if (!has_shm || shm_info.shmaddr == (char *)-1) {
                if (shm_info.shmid >= 0) { shmctl(shm_info.shmid, IPC_RMID, NULL); shm_info.shmid = -1; }
                XDestroyImage(image); image = NULL;
            }
        }
    }
    fprintf(stderr, "[x11-cap] %dx%d@(%d,%d) damage=%d shm=%d\n",
            rw, rh, rx, ry, has_damage ? 1 : 0, has_shm ? 1 : 0);

    int fps = x->target_fps > 0 ? x->target_fps : 60;
    int64_t interval_us = 1000000LL / fps;
    int64_t next_us = mono_us();
    int xfd = ConnectionNumber(dpy);

    while (!atomic_load(&x->stop_req)) {
        int64_t now = mono_us();
        bool settle = atomic_exchange(&x->settle_req, false);
        bool due = (now >= next_us) || settle;
        if (!due) {
            int timeout_ms = (int)((next_us - now + 999) / 1000);
            if (timeout_ms > 100) timeout_ms = 100;
            if (timeout_ms < 0) timeout_ms = 0;
            struct pollfd pfd = { .fd = xfd, .events = POLLIN };
            if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN)) {
                while (XPending(dpy) > 0) {
                    XEvent ev; XNextEvent(dpy, &ev);
                    (void)ev; /* damage 事件僅作喚醒；到期才抓（原型簡化，見 REPORT-R2） */
                }
                due = true; /* 有事件即提前抓一幀（近似 damage 驅動） */
            }
            if (atomic_load(&x->stop_req)) break;
            if (!due) continue;
        }
        /* grab */
        XImage *img = NULL;
        bool img_owned_by_xlib = false;
        if (image && has_shm) {
            if (XShmGetImage(dpy, root, image, rx, ry, AllPlanes)) img = image;
        } else {
            img = XGetImage(dpy, root, rx, ry, (unsigned)rw, (unsigned)rh, AllPlanes, ZPixmap);
            img_owned_by_xlib = (img != NULL);
        }
        if (img && img->data && x->on_frame) {
            tr_frame_t f;
            memset(&f, 0, sizeof(f));
            f.width = (uint32_t)img->width;
            f.height = (uint32_t)img->height;
            f.stride = (uint32_t)img->bytes_per_line;
            f.drm_format = ximage_to_drm_format(img);
            f.drm_modifier = 0;
            f.dmabuf_fd = -1;
            f.shm_data = (const uint8_t *)img->data;
            f.shm_size = (size_t)img->bytes_per_line * (size_t)img->height;
            f.pts_us = mono_us();
            f.is_dmabuf = false;
            f.is_settle = settle;
            f.y_invert = false;
            x->on_frame(&f, x->userdata);
        }
        if (img_owned_by_xlib) XDestroyImage(img);
        next_us = mono_us() + interval_us;
    }
    if (damage != None) XDamageDestroy(dpy, damage);
    if (image) {
        if (has_shm && shm_info.shmid >= 0) XShmDetach(dpy, &shm_info);
        XDestroyImage(image);
    }
    if (shm_info.shmid >= 0) {
        if (shm_info.shmaddr && shm_info.shmaddr != (char *)-1) shmdt(shm_info.shmaddr);
        shmctl(shm_info.shmid, IPC_RMID, NULL);
    }
    XCloseDisplay(dpy);
    return NULL;
}

void *tr_capture_x11_create(const char *display_id, int target_fps,
                            tr_frame_cb on_frame, tr_cursor_cb on_cursor, void *userdata) {
    if (!on_frame) return NULL;
    tr_capture_x11_t *x = (tr_capture_x11_t *)calloc(1, sizeof(*x));
    if (!x) return NULL;
    if (display_id && display_id[0]) snprintf(x->display_id, sizeof(x->display_id), "%s", display_id);
    x->target_fps = target_fps > 0 ? target_fps : 60;
    x->on_frame = on_frame;
    x->on_cursor = on_cursor;
    x->userdata = userdata;
    atomic_init(&x->stop_req, false);
    atomic_init(&x->settle_req, false);
    atomic_init(&x->show_cursor, false);
    return x;
}

int tr_capture_x11_start(void *impl) {
    tr_capture_x11_t *x = (tr_capture_x11_t *)impl;
    if (!x || x->started) return -1;
    atomic_store(&x->stop_req, false);
    if (pthread_create(&x->thread, NULL, x11_thread_main, x) != 0) return -1;
    x->started = true;
    return 0;
}

void tr_capture_x11_stop(void *impl) {
    tr_capture_x11_t *x = (tr_capture_x11_t *)impl;
    if (!x || !x->started) return;
    atomic_store(&x->stop_req, true);
    pthread_join(x->thread, NULL);
    x->started = false;
}

void tr_capture_x11_destroy(void *impl) {
    tr_capture_x11_t *x = (tr_capture_x11_t *)impl;
    if (!x) return;
    tr_capture_x11_stop(x);
    free(x);
}

void tr_capture_x11_request_settle(void *impl) {
    tr_capture_x11_t *x = (tr_capture_x11_t *)impl;
    if (x) atomic_store(&x->settle_req, true);
}

void tr_capture_x11_set_show_cursor(void *impl, bool show) {
    tr_capture_x11_t *x = (tr_capture_x11_t *)impl;
    if (x) atomic_store(&x->show_cursor, show); /* X11 幀不含游標，此旗標僅記錄（見檔頭） */
}

int tr_capture_x11_list_displays(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) return -1;
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) return -1;
    int screen = DefaultScreen(dpy);
    Window root = RootWindow(dpy, screen);
    int count = 0;
    bool any_primary = false;
    int rr_major = 0, rr_minor = 0;
    if (XRRQueryExtension(dpy, &rr_major, &rr_minor)) {
        XRRScreenResources *res = XRRGetScreenResources(dpy, root);
        RROutput primary = res ? XRRGetOutputPrimary(dpy, root) : None;
        if (res) {
            for (int i = 0; i < res->noutput && count < max_out; i++) {
                XRROutputInfo *info = XRRGetOutputInfo(dpy, res, res->outputs[i]);
                if (!info) continue;
                if (info->connection == RR_Connected && info->crtc != None && info->name) {
                    XRRCrtcInfo *crtc = XRRGetCrtcInfo(dpy, res, info->crtc);
                    if (crtc && crtc->width > 0 && crtc->height > 0) {
                        tr_display_t *d = &out[count];
                        memset(d, 0, sizeof(*d));
                        snprintf(d->id, sizeof(d->id), "%s", info->name);
                        snprintf(d->name, sizeof(d->name), "%s", info->name);
                        d->x = crtc->x; d->y = crtc->y;
                        d->width = (int32_t)crtc->width; d->height = (int32_t)crtc->height;
                        d->scale = 1.0f;
                        /* refresh: 由 mode 估算，失敗用 60 */
                        d->refresh_hz = 60;
                        for (int m = 0; m < res->nmode; m++) {
                            if (res->modes[m].id == crtc->mode) {
                                double hz = (double)res->modes[m].dotClock /
                                    ((double)res->modes[m].hTotal * (double)res->modes[m].vTotal);
                                if (hz > 1.0 && hz < 500.0) d->refresh_hz = (int32_t)(hz + 0.5);
                                break;
                            }
                        }
                        d->primary = (primary != None && res->outputs[i] == primary);
                        if (d->primary) any_primary = true;
                        d->headless = false;
                        count++;
                    }
                    if (crtc) XRRFreeCrtcInfo(crtc);
                }
                XRRFreeOutputInfo(info);
            }
            XRRFreeScreenResources(res);
        }
    }
    if (count == 0 && max_out > 0) {
        tr_display_t *d = &out[0];
        memset(d, 0, sizeof(*d));
        snprintf(d->id, sizeof(d->id), "screen%d", screen);
        snprintf(d->name, sizeof(d->name), "X11 screen %d", screen);
        d->width = DisplayWidth(dpy, screen);
        d->height = DisplayHeight(dpy, screen);
        d->refresh_hz = 60;
        d->scale = 1.0f;
        d->primary = true;
        count = 1;
        any_primary = true;
    }
    if (count > 0 && !any_primary) out[0].primary = true;
    XCloseDisplay(dpy);
    return count;
}
