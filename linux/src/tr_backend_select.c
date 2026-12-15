#include "tr_backend_select.h"
#include <strings.h>
#include <stdlib.h>
#include <string.h>

static bool env_nonempty(const char *name) {
    const char *v = getenv(name);
    return v && v[0] != '\0';
}

bool tr_backend_uses_x11(void) {
    const char *ov = getenv("TAILREMOTE_BACKEND");
    if (ov && ov[0]) {
        if (strcasecmp(ov, "x11") == 0) return true;
        if (strcasecmp(ov, "wayland") == 0) return false;
        return false; /* portal 或未知值: 非 X11 */
    }
    if (env_nonempty("HYPRLAND_INSTANCE_SIGNATURE")) return false;
    if (env_nonempty("WAYLAND_DISPLAY")) return false; /* 含 XWayland 會話 */
    return env_nonempty("DISPLAY");
}

bool tr_backend_uses_portal(void) {
    const char *ov = getenv("TAILREMOTE_BACKEND");
    if (ov && ov[0]) {
        if (strcasecmp(ov, "portal") == 0) return true;
        if (strcasecmp(ov, "x11") == 0 || strcasecmp(ov, "wayland") == 0) return false;
    }
    if (!env_nonempty("WAYLAND_DISPLAY")) return false;
    if (env_nonempty("HYPRLAND_INSTANCE_SIGNATURE")) return false;
    const char *desk = getenv("XDG_CURRENT_DESKTOP");
    if (!desk || !desk[0]) return false;
    /* 大小寫不敏感子字串比對 GNOME/KDE */
    for (size_t i = 0; desk[i]; i++) {
        if (strncasecmp(desk + i, "GNOME", 5) == 0) return true;
        if (strncasecmp(desk + i, "KDE", 3) == 0) return true;
    }
    return false;
}
