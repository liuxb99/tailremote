#pragma once
/*
 * xdg-desktop-portal ScreenCast + RemoteDesktop backend (R3).
 * 正式 P0 路線 (GNOME/KDE Wayland)。呼叫序見 REPORT-R2 §4 / REPORT-R3。
 * 編譯守衛: TAILREMOTE_HAS_PORTAL (GIO + PipeWire 同時可用時定義)。
 * 運行驗證: BLOCKED — 本機無 portal session bus；僅 FSM 單元測試通過
 *            (tests/test_portal_fsm.c, mock D-Bus 回應純函式層)。
 * 依賴 (Debian): 建置期 libglib2.0-dev + libpipewire-0.3-dev；
 *                運行期 libglib2.0-0t64 + 使用者 session bus + xdg-desktop-portal
 *                backend (xdg-desktop-portal-gnome/-kde) + pipewire。
 *                選 GIO 而非 libdbus: Response 訊號訂閱/主迴圈整合為 GIO 原生模式，
 *                且 glib 運行時在 Debian 桌面為常態既有件；代價是多一組相依。
 */
#include "tr_capture.h"
#include "tr_input.h"
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define TR_PORTAL_BUS_NAME      "org.freedesktop.portal.Desktop"
#define TR_PORTAL_SCREENCAST    "org.freedesktop.portal.ScreenCast"
#define TR_PORTAL_REMOTE_DESK   "org.freedesktop.portal.RemoteDesktop"
#define TR_PORTAL_REQUEST_IFACE "org.freedesktop.portal.Request"
/* SelectSources types / cursor_mode (portal API v2) */
#define TR_PORTAL_SOURCE_MONITOR  1u
#define TR_PORTAL_SOURCE_WINDOW   2u
#define TR_PORTAL_SOURCE_VIRTUAL  4u
#define TR_PORTAL_CURSOR_HIDDEN   1u
#define TR_PORTAL_CURSOR_EMBEDDED 2u
#define TR_PORTAL_CURSOR_METADATA 4u

/* 建立 portal capture（尚未 Start；token_hex 供 Request handle 命名，內部產生）。
 * restore_token 可為 NULL；成功 Start 後以 tr_portal_restore_token() 取回新 token 持久化。 */
void *tr_portal_capture_create(const char *display_hint /* unused in v1: portal 由使用者選源 */, int target_fps,
                               bool allow_restore, const char *restore_token,
                               tr_frame_cb on_frame, tr_cursor_cb on_cursor, void *userdata);
#ifdef __cplusplus
}
#endif
