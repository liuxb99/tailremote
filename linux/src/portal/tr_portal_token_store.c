#include "portal/tr_portal_token_store.h"
#include "tr_settings.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool tr_portal_token_store_path(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *override = getenv("TAILREMOTE_PORTAL_TOKENS_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/portal-restore-tokens.conf", dir);
    return n > 0 && (size_t)n < cap;
}

static bool token_sane(const char *tok) {
    if (!tok || !tok[0]) return true; /* empty = omit */
    size_t n = strlen(tok);
    if (tok[0] == ' ' || tok[n - 1] == ' ' || tok[0] == '\t' || tok[n - 1] == '\t') return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)tok[i];
        if (c == '\n' || c == '\r' || c < 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool tr_portal_token_load(char *sc_out, size_t sc_cap, char *rd_out, size_t rd_cap) {
    if (sc_out && sc_cap) sc_out[0] = '\0';
    if (rd_out && rd_cap) rd_out[0] = '\0';
    char path[PATH_MAX];
    if (!tr_portal_token_store_path(path, sizeof(path))) return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        /* strip trailing CR/LF */
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *key = line;
        const char *val = eq + 1;
        char *dst = NULL;
        size_t cap = 0;
        if (strcmp(key, "screencast") == 0) { dst = sc_out; cap = sc_cap; }
        else if (strcmp(key, "remotedesktop") == 0) { dst = rd_out; cap = rd_cap; }
        else continue;
        if (!dst || cap == 0) continue;
        size_t vl = strlen(val);
        if (vl >= cap) vl = cap - 1;
        memcpy(dst, val, vl);
        dst[vl] = '\0';
    }
    fclose(f);
    return true;
}

bool tr_portal_token_save(const char *screencast_token, const char *remotedesktop_token) {
    if (!token_sane(screencast_token) || !token_sane(remotedesktop_token)) return false;
    char content[4096];
    size_t off = 0;
    if (screencast_token && screencast_token[0]) {
        int n = snprintf(content + off, sizeof(content) - off, "screencast=%s\n", screencast_token);
        if (n <= 0 || (size_t)n >= sizeof(content) - off) return false;
        off += (size_t)n;
    }
    if (remotedesktop_token && remotedesktop_token[0]) {
        int n = snprintf(content + off, sizeof(content) - off, "remotedesktop=%s\n", remotedesktop_token);
        if (n <= 0 || (size_t)n >= sizeof(content) - off) return false;
        off += (size_t)n;
    }
    char path[PATH_MAX];
    if (!tr_portal_token_store_path(path, sizeof(path))) return false;
    return tr_settings_write_atomic_0600(path, content, off);
}
