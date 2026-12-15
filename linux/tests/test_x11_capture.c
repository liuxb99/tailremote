#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/*
 * X11 backend smoke test (R2 prototype).
 * 無 DISPLAY 或無 X server 時 exit 77（ctest SKIP）。
 * 流程: Xvfb 上自繪紅色窗 -> list_displays -> capture 抓幀驗紅像素+hash+存 PPM
 *       -> XTest mouse_move 驗 XQueryPointer 位置 -> 按鍵/按鈕不崩。
 * 路徑性質: X11 幀 is_dmabuf=false(SHM/XRGB8888) -> NVENC 直接可用(E1) /
 *           VA-API 需走 E5 CPU RGB->NV12（本測試不驗編碼，僅驗擷取/輸入）。
 */
#include "tr_capture.h"
#include "tr_input.h"
#include "tr_backend_select.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <X11/Xlib.h>

typedef struct {
    atomic_int frames;
    atomic_int red_found;
    atomic_int first_done;
    uint32_t first_w, first_h, first_stride, first_fmt;
    uint64_t first_hash;
    uint8_t *first_copy; /* RGB888 (P6 用) */
} cap_state_t;

static uint64_t fnv1a64(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

static void on_frame(const tr_frame_t *f, void *ud) {
    cap_state_t *s = (cap_state_t *)ud;
    if (!f || f->is_dmabuf || !f->shm_data) return;
    atomic_fetch_add(&s->frames, 1);
    int first = atomic_exchange(&s->first_done, 1) == 0;
    if (first) {
        s->first_w = f->width; s->first_h = f->height;
        s->first_stride = f->stride; s->first_fmt = f->drm_format;
        s->first_hash = fnv1a64(f->shm_data, f->shm_size);
        size_t npix = (size_t)f->width * f->height;
        s->first_copy = (uint8_t *)malloc(npix * 3);
        if (s->first_copy) {
            for (uint32_t row = 0; row < f->height; row++)
            for (uint32_t col = 0; col < f->width; col++) {
                size_t i = (size_t)row * f->width + col;
                const uint8_t *px = f->shm_data + (size_t)row * f->stride + (size_t)col * 4;
                s->first_copy[i * 3 + 0] = px[2];
                s->first_copy[i * 3 + 1] = px[1];
                s->first_copy[i * 3 + 2] = px[0];
            }
        }
    }
    if (!atomic_load(&s->red_found)) {
        size_t npix = (size_t)f->width * f->height;
        for (size_t i = 0; i < npix; i++) {
            size_t row = i / f->width, col = i % f->width;
            const uint8_t *px = f->shm_data + row * f->stride + col * 4;
            if (px[2] > 200 && px[1] < 60 && px[0] < 60) { atomic_store(&s->red_found, 1); break; }
        }
    }
}

static int wait_for(atomic_int *v, int target, int timeout_ms) {
    for (int ms = 0; ms < timeout_ms; ms += 10) {
        if (atomic_load(v) >= target) return 1;
        usleep(10000);
    }
    return atomic_load(v) >= target;
}

int main(void) {
    if (!getenv("DISPLAY") || !getenv("DISPLAY")[0]) { printf("SKIP no DISPLAY\n"); return 77; }
    if (!tr_backend_uses_x11() && !getenv("TAILREMOTE_BACKEND")) {
        printf("SKIP backend not X11 (WAYLAND_DISPLAY/HYPRLAND set)\n"); return 77;
    }
    Display *probe = XOpenDisplay(NULL);
    if (!probe) { printf("SKIP cannot open DISPLAY=%s\n", getenv("DISPLAY")); return 77; }
    int scr = DefaultScreen(probe);
    int sw = DisplayWidth(probe, scr), sh = DisplayHeight(probe, scr);
    printf("DISPLAY=%s screen=%dx%d\n", getenv("DISPLAY"), sw, sh);

    /* 自繪紅色窗 300x200@(50,50) 作為已知非黑內容 */
    Window win = XCreateSimpleWindow(probe, RootWindow(probe, scr), 50, 50, 300, 200, 0, 0, 0);
    XMapWindow(probe, win);
    XFlush(probe);
    usleep(200000);
    GC gc = XCreateGC(probe, win, 0, NULL);
    XColor red; red.red = 65535; red.green = 0; red.blue = 0;
    Colormap cmap = DefaultColormap(probe, scr);
    XAllocColor(probe, cmap, &red);
    XSetForeground(probe, gc, red.pixel);
    XFillRectangle(probe, win, gc, 0, 0, 300, 200);
    XFlush(probe);
    XSync(probe, False);
    usleep(200000);

    /* 1) list_displays */
    tr_display_t disps[16];
    int nd = tr_capture_list_displays(disps, 16);
    printf("list_displays=%d", nd);
    for (int i = 0; i < nd && i < 16; i++)
        printf(" [%s %dx%d@%d primary=%d]", disps[i].id, disps[i].width, disps[i].height, disps[i].refresh_hz, disps[i].primary ? 1 : 0);
    printf("\n");
    if (nd <= 0) { printf("FAIL list_displays\n"); return 1; }

    /* 2) capture */
    cap_state_t st;
    memset(&st, 0, sizeof(st));
    atomic_init(&st.frames, 0); atomic_init(&st.red_found, 0); atomic_init(&st.first_done, 0);
    tr_capture_t *cap = tr_capture_create(NULL, 30, on_frame, NULL, &st);
    if (!cap) { printf("FAIL capture_create\n"); return 1; }
    if (tr_capture_start(cap) != 0) { printf("FAIL capture_start\n"); return 1; }
    int got = wait_for(&st.red_found, 1, 5000);
    usleep(300000);
    tr_capture_stop(cap);
    tr_capture_destroy(cap);
    printf("capture frames=%d red=%d first=%ux%u stride=%u fmt=0x%x hash=%016llx\n",
           atomic_load(&st.frames), atomic_load(&st.red_found),
           st.first_w, st.first_h, st.first_stride, st.first_fmt,
           (unsigned long long)st.first_hash);
    const char *ppm = getenv("TR_X11_TEST_PPM");
    if (!ppm) ppm = "/tmp/tr_x11_frame.ppm";
    if (st.first_copy && st.first_w && st.first_h) {
        FILE *fp = fopen(ppm, "wb");
        if (fp) {
            fprintf(fp, "P6\n%u %u\n255\n", st.first_w, st.first_h);
            fwrite(st.first_copy, 1, (size_t)st.first_w * st.first_h * 3, fp);
            fclose(fp);
            printf("ppm=%s\n", ppm);
        }
    }
    free(st.first_copy);
    if (!got || atomic_load(&st.frames) == 0) { printf("FAIL capture no red frame\n"); return 1; }

    /* 3) input: move + pointer query */
    tr_input_t *in = tr_input_create();
    if (!in) { printf("FAIL input_create\n"); return 1; }
    tr_input_mouse_move(in, 0.75, 0.75);
    XSync(probe, False);
    usleep(100000);
    Window rret, cret; int rx = 0, ry = 0, wx = 0, wy = 0; unsigned mask = 0;
    XQueryPointer(probe, RootWindow(probe, scr), &rret, &cret, &rx, &ry, &wx, &wy, &mask);
    int expect_x = (int)(0.75 * (sw - 1) + 0.5), expect_y = (int)(0.75 * (sh - 1) + 0.5);
    int dx = rx - expect_x; if (dx < 0) dx = -dx;
    int dy = ry - expect_y; if (dy < 0) dy = -dy;
    printf("pointer=(%d,%d) expect~(%d,%d) delta=(%d,%d)\n", rx, ry, expect_x, expect_y, dx, dy);
    tr_input_mouse_button(in, 0, true);
    tr_input_mouse_button(in, 0, false);
    tr_input_key(in, "KeyA", true, 0);
    tr_input_key(in, "KeyA", false, 0);
    tr_input_key(in, "ControlLeft", true, TR_MOD_CTRL);
    tr_input_key(in, "KeyC", true, TR_MOD_CTRL);
    tr_input_key(in, "KeyC", false, TR_MOD_CTRL);
    tr_input_key(in, "ControlLeft", false, 0);
    tr_input_release_all(in);
    tr_input_destroy(in);
    XCloseDisplay(probe);
    if (dx > 2 || dy > 2) { printf("FAIL pointer position\n"); return 1; }
    printf("PASS x11 capture+input (red frame + pointer move verified)\n");
    return 0;
}
