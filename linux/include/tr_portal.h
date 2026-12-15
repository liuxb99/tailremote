#pragma once
/*
 * xdg-desktop-portal ScreenCast + RemoteDesktop backend — DESIGN ONLY (R3 待辦).
 * 本檔為介面骨架，未實作、未編入建置（見 REPORT-R2 Portal 章節完整 D-Bus 呼叫序）。
 *
 * 正式路線（Lead 裁示 P0）: GNOME/KDE Wayland 無 wlr-screencopy/wlr-virtual-pointer，
 * 唯一官方擷取/注入路徑是 portal:
 *   擷取: org.freedesktop.portal.ScreenCast -> PipeWire stream 節點幀
 *   輸入: org.freedesktop.portal.RemoteDesktop（需 ScreenCast session 授權後的 device）
 *   剪貼簿: 現行 wl-copy/wl-paste 在 GNOME/KDE Wayland 仍可用（wl-clipboard 通用），不需 portal
 * 幀接入點: PipeWire buffer -> 解出 DMA-BUF fd 或 SHM -> 填 tr_frame_t（見 tr_capture.h）
 *   DMA-BUF -> VA-API VPP 硬匯入 (E6) / NVENC 需降級 SHM (E4)
 *   SHM     -> NVENC 直接 (E1) / VA-API CPU 色轉 (E5)
 * 權限互動: 使用者授權彈窗（portal backend 依桌面環境），與上游零打擾模型衝突，R3 需 UX 定案。
 */
#include "tr_capture.h"
#include "tr_input.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* D-Bus 介面常數（實作時以 GDBus 或自寫 D-Bus 擇一；Debian 需 libglib2.0-dev 或等價） */
#define TR_PORTAL_BUS_NAME   "org.freedesktop.portal.Desktop"
#define TR_PORTAL_SCREENCAST "org.freedesktop.portal.ScreenCast"
#define TR_PORTAL_REMOTE_DESK "org.freedesktop.portal.RemoteDesktop"
#define TR_PORTAL_REQUEST_PREFIX "org.freedesktop.portal.Request"

typedef enum {
    TR_PORTAL_STATE_IDLE = 0,        /* 未建立 session */
    TR_PORTAL_STATE_CREATED,         /* CreateSession 完成，待 SelectSources */
    TR_PORTAL_STATE_SELECTED,        /* SelectSources 完成，待 Start（使用者授權） */
    TR_PORTAL_STATE_STREAMING,       /* Start 完成，PipeWire 節點串流中 */
    TR_PORTAL_STATE_FAILED,
} tr_portal_state_t;

typedef struct tr_portal tr_portal_t;

/* --- ScreenCast 擷取（R3） --- */
tr_portal_t *tr_portal_capture_create(const char *display_hint, int target_fps,
                                      bool allow_restore_token,
                                      tr_frame_cb on_frame, tr_cursor_cb on_cursor,
                                      void *userdata);
int tr_portal_capture_start(tr_portal_t *p);   /* CreateSession->SelectSources->Start->OpenPipeWireRemote */
void tr_portal_capture_stop(tr_portal_t *p);
void tr_portal_capture_destroy(tr_portal_t *p);
tr_portal_state_t tr_portal_capture_state(const tr_portal_t *p);
/* PipeWire 幀 -> tr_frame_t 的轉接註冊點（R3 實作: pw_stream_process 廣播至 on_frame） */

/* --- RemoteDesktop 輸入（R3，需 ScreenCast session handle） --- */
tr_input_t *tr_portal_input_create(tr_portal_t *session);
void tr_portal_input_destroy(tr_input_t *in);
/* 介面同 tr_input_*：NotifyPointerMotionAbsolute / NotifyPointerButton /
 * NotifyKeyboardKeycode（evdev keycode，portal 協定即 evdev，無 +8 轉換）。 */

#ifdef __cplusplus
}
#endif
