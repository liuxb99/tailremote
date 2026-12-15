#include "tr_backend_select.h"
#include <strings.h>
#include <stdlib.h>

static bool env_nonempty(const char *name) {
    const char *v = getenv(name);
    return v && v[0] != '\0';
}

bool tr_backend_uses_x11(void) {
    const char *ov = getenv("TAILREMOTE_BACKEND");
    if (ov && ov[0]) {
        if (strcasecmp(ov, "x11") == 0) return true;
        if (strcasecmp(ov, "wayland") == 0) return false;
    }
    if (env_nonempty("HYPRLAND_INSTANCE_SIGNATURE")) return false;
    if (env_nonempty("WAYLAND_DISPLAY")) return false; /* 含 XWayland 會話 */
    return env_nonempty("DISPLAY");
}
