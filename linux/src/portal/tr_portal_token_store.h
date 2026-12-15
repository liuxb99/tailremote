#pragma once
/*
 * Portal restore-token store (R7).
 * Path convention aligned with upstream settings: same config dir as
 * settings.json (tr_settings_config_dir), dedicated file
 * "portal-restore-tokens.conf", written via tr_settings_write_atomic_0600
 * (0600 + atomic rename). Tokens are local-only credentials-equivalents:
 * never logged, never leave the machine. Format: key=value lines
 * ("screencast=…", "remotedesktop=…"); value = rest of line after first '='.
 * Test override: env TAILREMOTE_PORTAL_TOKENS_PATH.
 */
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

bool tr_portal_token_store_path(char *out, size_t cap);
/* Load both tokens (empty strings when absent). Returns true if file existed. */
bool tr_portal_token_load(char *sc_out, size_t sc_cap, char *rd_out, size_t rd_cap);
/* Persist both tokens atomically (0600). Empty token omits its line.
 * Rejects tokens containing CR/LF or surrounding whitespace. */
bool tr_portal_token_save(const char *screencast_token, const char *remotedesktop_token);

#ifdef __cplusplus
}
#endif
