#include "tr_portal_fsm.h"
#include <string.h>

static void copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void tr_portal_fsm_init(tr_portal_fsm_t *fsm) {
    tr_portal_fsm_init_with_token(fsm, NULL);
}

void tr_portal_fsm_init_with_token(tr_portal_fsm_t *fsm, const char *restore_token_or_null) {
    if (!fsm) return;
    memset(fsm, 0, sizeof(*fsm));
    fsm->state = TR_PF_IDLE;
    if (restore_token_or_null && restore_token_or_null[0]) {
        copy_str(fsm->token_in, sizeof(fsm->token_in), restore_token_or_null);
        fsm->has_token_in = fsm->token_in[0] != '\0';
    }
}

static tr_portal_action_t fail(tr_portal_fsm_t *fsm, bool cancelled) {
    fsm->state = TR_PF_FAILED;
    fsm->cancelled = cancelled;
    return TR_PA_ABORT;
}

tr_portal_action_t tr_portal_fsm_handle(tr_portal_fsm_t *fsm, const tr_portal_event_t_in *ev) {
    if (!fsm || !ev) return TR_PA_ABORT;
    switch (ev->type) {
    case TR_PE_STOP:
        fsm->state = TR_PF_IDLE;
        return TR_PA_ABORT;
    case TR_PE_RESPONSE_CANCEL:
        return fail(fsm, true); /* user said no: never fallback-retry */
    case TR_PE_RESPONSE_ERROR:
        /* R7: rejected restore token -> one fallback without token. */
        if (fsm->has_token_in && !fsm->token_fallback_used &&
            (fsm->state == TR_PF_SESSION_CREATED || fsm->state == TR_PF_SOURCES_SELECTED)) {
            fsm->token_fallback_used = true;
            fsm->has_token_in = false;
            fsm->token_in[0] = '\0';
            fsm->state = TR_PF_SESSION_CREATED;
            return TR_PA_CALL_SELECT_SOURCES;
        }
        return fail(fsm, false);
    case TR_PE_DBUS_ERROR:
    case TR_PE_PW_ERROR:
        return fail(fsm, false);
    case TR_PE_SESSION_CREATED:
        if (fsm->state != TR_PF_IDLE) return fail(fsm, false);
        if (!ev->str_arg || !ev->str_arg[0]) return fail(fsm, false);
        copy_str(fsm->session_handle, sizeof(fsm->session_handle), ev->str_arg);
        fsm->state = TR_PF_SESSION_CREATED;
        return TR_PA_CALL_SELECT_SOURCES;
    case TR_PE_SELECT_OK:
        if (fsm->state != TR_PF_SESSION_CREATED || ev->response_code != 0) return fail(fsm, ev->response_code != 0);
        fsm->state = TR_PF_SOURCES_SELECTED;
        return TR_PA_CALL_START;
    case TR_PE_START_OK:
        if (fsm->state != TR_PF_SOURCES_SELECTED || ev->response_code != 0) return fail(fsm, ev->response_code != 0);
        if (ev->node_id == 0 || ev->width <= 0 || ev->height <= 0) return fail(fsm, false);
        fsm->node_id = ev->node_id;
        fsm->width = ev->width;
        fsm->height = ev->height;
        if (ev->str_arg && ev->str_arg[0]) {
            copy_str(fsm->restore_token, sizeof(fsm->restore_token), ev->str_arg);
            fsm->has_restore_token = true;
        }
        fsm->state = TR_PF_STARTED;
        return TR_PA_CALL_OPEN_PW;
    case TR_PE_PW_CONNECTED:
        if (fsm->state != TR_PF_STARTED) return fail(fsm, false);
        fsm->state = TR_PF_PW_CONNECTED;
        return TR_PA_CONNECT_PW_STREAM;
    case TR_PE_PW_FIRST_FRAME:
        if (fsm->state != TR_PF_PW_CONNECTED && fsm->state != TR_PF_STREAMING) return fail(fsm, false);
        fsm->state = TR_PF_STREAMING;
        return TR_PA_DONE;
    }
    return fail(fsm, false);
}

void tr_portal_rfsm_init(tr_portal_rfsm_t *fsm) {
    tr_portal_rfsm_init_with_token(fsm, NULL);
}

void tr_portal_rfsm_init_with_token(tr_portal_rfsm_t *fsm, const char *restore_token_or_null) {
    if (!fsm) return;
    memset(fsm, 0, sizeof(*fsm));
    fsm->state = TR_RF_IDLE;
    if (restore_token_or_null && restore_token_or_null[0]) {
        copy_str(fsm->token_in, sizeof(fsm->token_in), restore_token_or_null);
        fsm->has_token_in = fsm->token_in[0] != '\0';
    }
}

static tr_portal_raction_t rfail(tr_portal_rfsm_t *fsm, bool cancelled) {
    fsm->state = TR_RF_FAILED;
    fsm->cancelled = cancelled;
    return TR_RA_ABORT;
}

tr_portal_raction_t tr_portal_rfsm_handle(tr_portal_rfsm_t *fsm, const tr_portal_event_t_in *ev) {
    if (!fsm || !ev) return TR_RA_ABORT;
    switch (ev->type) {
    case TR_PE_STOP:
        fsm->state = TR_RF_IDLE;
        return TR_RA_ABORT;
    case TR_PE_RESPONSE_CANCEL:
        return rfail(fsm, true);
    case TR_PE_RESPONSE_ERROR:
        if (fsm->has_token_in && !fsm->token_fallback_used &&
            (fsm->state == TR_RF_SESSION_CREATED || fsm->state == TR_RF_DEVICES_SELECTED)) {
            fsm->token_fallback_used = true;
            fsm->has_token_in = false;
            fsm->token_in[0] = '\0';
            fsm->state = TR_RF_SESSION_CREATED;
            return TR_RA_CALL_SELECT_DEVICES;
        }
        return rfail(fsm, false);
    case TR_PE_DBUS_ERROR:
        return rfail(fsm, false);
    case TR_PE_SESSION_CREATED:
        if (fsm->state != TR_RF_IDLE) return rfail(fsm, false);
        if (!ev->str_arg || !ev->str_arg[0]) return rfail(fsm, false);
        copy_str(fsm->session_handle, sizeof(fsm->session_handle), ev->str_arg);
        fsm->state = TR_RF_SESSION_CREATED;
        return TR_RA_CALL_SELECT_DEVICES;
    case TR_PE_SELECT_OK:
        if (fsm->state != TR_RF_SESSION_CREATED || ev->response_code != 0) return rfail(fsm, ev->response_code != 0);
        fsm->state = TR_RF_DEVICES_SELECTED;
        return TR_RA_CALL_START;
    case TR_PE_START_OK:
        if (fsm->state != TR_RF_DEVICES_SELECTED || ev->response_code != 0) return rfail(fsm, ev->response_code != 0);
        fsm->state = TR_RF_STARTED;
        return TR_RA_DONE;
    default:
        return rfail(fsm, false);
    }
}

/* ---------- R6 pure helpers ---------- */

uint32_t tr_portal_resolve_node(uint32_t arg_node, uint32_t bound_node) {
    if (arg_node != 0) return arg_node;
    return bound_node;
}

size_t tr_portal_sanitize_sender_token(const char *unique_name, char *out, size_t cap) {
    if (!out || cap == 0) return 0;
    const char *src = unique_name ? unique_name : "";
    size_t n = 0;
    bool first = true;
    for (size_t i = 0; src[i] != '\0'; i++) {
        char c = src[i];
        if (first && c == ':') { first = false; continue; }
        first = false;
        if (c == '.') c = '_';
        if (n + 1 >= cap) break;
        out[n++] = c;
    }
    out[n] = '\0';
    if (n == 0) {
        const char *fb = "unknown";
        size_t m = strlen(fb);
        if (m >= cap) m = cap - 1;
        memcpy(out, fb, m);
        out[m] = '\0';
        return m;
    }
    return n;
}

bool tr_portal_choose_offer(const tr_portal_offer_t *offers, size_t n,
                            tr_portal_format_rank_fn rank_fn, void *rank_ud,
                            size_t *chosen_idx) {
    if (!offers || n == 0 || !rank_fn || !chosen_idx) return false;
    bool have_explicit = false;
    for (size_t i = 0; i < n; i++) if (offers[i].has_modifier) { have_explicit = true; break; }
    int best_rank = 1000;
    int best_mod_penalty = 1000;
    size_t best = 0;
    bool found = false;
    for (size_t i = 0; i < n; i++) {
        int rank = rank_fn(offers[i].format_id, rank_ud);
        if (rank >= 100) continue;
        if (have_explicit && !offers[i].has_modifier) continue;
        int mod_penalty = !offers[i].has_modifier ? 2 : (offers[i].modifier == 0 ? 0 : 1);
        if (!found || rank < best_rank || (rank == best_rank && mod_penalty < best_mod_penalty)) {
            found = true;
            best_rank = rank;
            best_mod_penalty = mod_penalty;
            best = i;
        }
    }
    if (!found) return false;
    *chosen_idx = best;
    return true;
}

bool tr_portal_frame_stride(uint32_t width, uint32_t height, uint32_t chunk_size,
                            uint32_t *stride_out) {
    if (!stride_out || width == 0 || height == 0) return false;
    uint64_t min_stride = (uint64_t)width * 4ULL;
    if ((uint64_t)chunk_size < min_stride * (uint64_t)height) return false;
    uint32_t stride;
    if (chunk_size % height == 0) {
        uint32_t per_row = chunk_size / height;
        stride = per_row >= min_stride ? per_row : (uint32_t)min_stride;
    } else {
        stride = (uint32_t)min_stride;
    }
    *stride_out = stride;
    return true;
}
