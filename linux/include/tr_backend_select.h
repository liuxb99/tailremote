#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/*
 * Backend selection (R2 prototype):
 *  - TAILREMOTE_BACKEND=x11|wayland 顯式覆寫（測試用）
 *  - HYPRLAND_INSTANCE_SIGNATURE 或 WAYLAND_DISPLAY 有值 -> Wayland（原路徑，含 XWayland）
 *  - 否則 DISPLAY 有值 -> X11
 *  - 皆無 -> Wayland（與上游相同，原路徑不回歸）
 */
bool tr_backend_uses_x11(void);
#ifdef __cplusplus
}
#endif
