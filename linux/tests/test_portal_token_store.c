#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Token store round-trip + permission test (R7). Exit non-zero on failure. */
#include "portal/tr_portal_token_store.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fail = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL %s\n", msg); g_fail++; } \
    else { printf("ok: %s\n", msg); } \
} while (0)

int main(void) {
    char tmpl[] = "/tmp/tr-token-store-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) { printf("FAIL mkdtemp\n"); return 1; }
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/tokens.conf", dir);
    setenv("TAILREMOTE_PORTAL_TOKENS_PATH", path, 1);

    char pbuf[PATH_MAX];
    CHECK(tr_portal_token_store_path(pbuf, sizeof(pbuf)) && strcmp(pbuf, path) == 0,
          "store path honors override env");

    /* missing file: load false, empties */
    char sc[256], rd[256];
    strcpy(sc, "dirty"); strcpy(rd, "dirty");
    CHECK(!tr_portal_token_load(sc, sizeof(sc), rd, sizeof(rd)) && sc[0] == '\0' && rd[0] == '\0',
          "missing file -> false + empty tokens");

    /* save both, check 0600 + roundtrip */
    CHECK(tr_portal_token_save("sc-token-AAA=", "rd-token-BBB"), "save both succeeds");
    struct stat st;
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "stored file mode is 0600");
    CHECK(tr_portal_token_load(sc, sizeof(sc), rd, sizeof(rd)), "load after save");
    CHECK(strcmp(sc, "sc-token-AAA=") == 0, "screencast token roundtrips (incl. '=' padding)");
    CHECK(strcmp(rd, "rd-token-BBB") == 0, "remotedesktop token roundtrips");

    /* overwrite one key with empty: other preserved, mode still 0600 */
    CHECK(tr_portal_token_save("sc-token-CCC", ""), "save with empty rd");
    CHECK(tr_portal_token_load(sc, sizeof(sc), rd, sizeof(rd)) &&
          strcmp(sc, "sc-token-CCC") == 0 && rd[0] == '\0', "empty rd omitted, sc updated");
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600, "mode still 0600 after rewrite");

    /* newline-bearing token rejected, file unchanged */
    CHECK(!tr_portal_token_save("bad\ntoken", "x"), "newline token rejected");
    CHECK(tr_portal_token_load(sc, sizeof(sc), rd, sizeof(rd)) &&
          strcmp(sc, "sc-token-CCC") == 0, "file unchanged after rejected save");

    unlink(path);
    rmdir(dir);
    if (g_fail) { printf("FAIL test_portal_token_store (%d)\n", g_fail); return 1; }
    printf("PASS test_portal_token_store (roundtrip + 0600 + rejection)\n");
    return 0;
}
