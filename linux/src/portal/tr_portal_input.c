#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/*
 * Portal RemoteDesktop input transport (R3). GIO D-Bus.
 * Runtime: BLOCKED (no portal on this host); compiles under -Werror.
 * VERIFY REQUIRED before runtime sign-off on a real desktop:
 *  - Notify* signatures below follow portal API memory
 *    (stream = screencast node id as 'u'); MUST cross-check against
 *    gir1.2-xdp-1.0 / libportal source on the target machine.
 *  - Host wiring gap: screencast node_id must be threaded from the
 *    capture session into input dispatch (host currently creates input
 *    independently). Prototype passes stored node id (0 until wired).
 */
#include "tr_portal_internal.h"
#include "portal/tr_portal_token_store.h"
#include "tr_portal.h"

#include <gio/gio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TR_PORTAL_OBJECT_PATH "/org/freedesktop/portal/desktop"
#define TR_PORTAL_CALL_TIMEOUT_MS 30000
#define TR_PORTAL_CONSENT_TIMEOUT_MS 120000

typedef struct tr_portal_input {
    GDBusConnection *conn;
    char session_handle[256];
    char screencast_session[256]; /* optional, for future node mapping */
    _Atomic uint32_t stream_node_id; /* bound screencast node (R6); 0 = unbound -> fail-closed */
    bool logged_no_node;
    tr_portal_rfsm_t fsm;
    pthread_mutex_t mu;
    uint32_t held_buttons;        /* DOM index bitmask */
    bool pressed_evdev[256];
} tr_portal_input_t;

typedef struct {
    GMainLoop *loop;
    uint32_t code;
    GVariant *results;
    bool got;
    bool timed_out;
} rin_wait_t;

static gboolean rin_timeout_cb(void *ud) {
    rin_wait_t *w = (rin_wait_t *)ud;
    w->timed_out = true;
    if (w->loop) g_main_loop_quit(w->loop);
    return G_SOURCE_REMOVE;
}

static void on_rin_response(GDBusConnection *conn, const gchar *sender,
                            const gchar *path, const gchar *iface,
                            const gchar *signal, GVariant *params, void *ud) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)signal;
    rin_wait_t *w = (rin_wait_t *)ud;
    uint32_t code = 2;
    GVariant *results = NULL;
    if (params && g_variant_is_of_type(params, G_VARIANT_TYPE("(ua{sv})"))) {
        g_variant_get(params, "(u@a{sv})", &code, &results);
    }
    w->code = code;
    if (w->results) g_variant_unref(w->results);
    w->results = results;
    w->got = true;
    if (w->loop) g_main_loop_quit(w->loop);
}

static char *rin_request_path(GDBusConnection *conn, const char *token) {
    const char *uniq = g_dbus_connection_get_unique_name(conn);
    char st[128];
    snprintf(st, sizeof(st), "%s", uniq ? uniq : "unknown");
    if (st[0] == ':') memmove(st, st + 1, strlen(st));
    for (char *p = st; *p; p++) if (*p == '.') *p = '_';
    return g_strdup_printf("/org/freedesktop/portal/desktop/request/%s/%s", st, token);
}

static char *rin_token(void) {
    static atomic_uint counter = 1;
    return g_strdup_printf("trin%u_%u", (unsigned)getpid(), atomic_fetch_add(&counter, 1));
}

static bool rin_call_wait(tr_portal_input_t *in, const char *method, GVariant *params,
                          const char *request_path, uint32_t *code_out, GVariant **results_out) {
    rin_wait_t w;
    memset(&w, 0, sizeof(w));
    w.loop = g_main_loop_new(NULL, FALSE);
    guint sub = g_dbus_connection_signal_subscribe(
        in->conn, TR_PORTAL_BUS_NAME, TR_PORTAL_REQUEST_IFACE, "Response",
        request_path, NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_rin_response, &w, NULL);
    guint timer = g_timeout_add(TR_PORTAL_CONSENT_TIMEOUT_MS, rin_timeout_cb, &w);
    GError *err = NULL;
    GVariant *reply = g_dbus_connection_call_sync(
        in->conn, TR_PORTAL_BUS_NAME, TR_PORTAL_OBJECT_PATH, TR_PORTAL_REMOTE_DESK,
        method, params, NULL, G_DBUS_CALL_FLAGS_NONE, TR_PORTAL_CALL_TIMEOUT_MS, NULL, &err);
    bool call_ok = (reply != NULL);
    if (reply) g_variant_unref(reply);
    if (err) {
        fprintf(stderr, "[portal-input] %s failed: %s\n", method, err->message);
        g_error_free(err);
    }
    if (call_ok) g_main_loop_run(w.loop);
    g_source_remove(timer);
    g_dbus_connection_signal_unsubscribe(in->conn, sub);
    g_main_loop_unref(w.loop);
    if (!call_ok || w.timed_out || !w.got) {
        if (w.results) g_variant_unref(w.results);
        return false;
    }
    *code_out = w.code;
    *results_out = w.results;
    return true;
}

static GVariant *rin_empty_dict(void) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    return g_variant_builder_end(&b);
}

static bool rin_feed(tr_portal_input_t *in, tr_portal_event_t type, uint32_t code,
                     const char *str_arg, tr_portal_raction_t *act_out) {
    tr_portal_event_t_in ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.response_code = code;
    ev.str_arg = str_arg;
    pthread_mutex_lock(&in->mu);
    *act_out = tr_portal_rfsm_handle(&in->fsm, &ev);
    if (ev.type == TR_PE_SESSION_CREATED) {
        snprintf(in->session_handle, sizeof(in->session_handle), "%s", in->fsm.session_handle);
    }
    pthread_mutex_unlock(&in->mu);
    return *act_out != TR_RA_ABORT;
}

static bool rin_do_create(tr_portal_input_t *in) {
    char *token = rin_token();
    char *rpath = rin_request_path(in->conn, token);
    GVariantBuilder opt;
    g_variant_builder_init(&opt, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opt, "{sv}", "session_handle_token", g_variant_new_string(token));
    g_variant_builder_add(&opt, "{sv}", "handle_token", g_variant_new_string(token));
    GVariant *params = g_variant_new("(a{sv})", &opt);
    g_variant_builder_clear(&opt);
    uint32_t code = 2;
    GVariant *results = NULL;
    bool ok = rin_call_wait(in, "CreateSession", params, rpath, &code, &results);
    g_variant_unref(params);
    g_free(token); g_free(rpath);
    if (!ok) { tr_portal_raction_t a; return rin_feed(in, TR_PE_DBUS_ERROR, 2, NULL, &a); }
    const char *handle = NULL;
    if (results) g_variant_lookup(results, "session_handle", "&o", &handle);
    char hc[256];
    snprintf(hc, sizeof(hc), "%s", handle ? handle : "");
    if (results) g_variant_unref(results);
    if (!hc[0] || code != 0) { tr_portal_raction_t a; return rin_feed(in, code == 1 ? TR_PE_RESPONSE_CANCEL : TR_PE_RESPONSE_ERROR, code, NULL, &a); }
    tr_portal_raction_t a;
    return rin_feed(in, TR_PE_SESSION_CREATED, 0, hc, &a);
}

static bool rin_call_simple(tr_portal_input_t *in, const char *method, GVariant *params,
                            const char *handle_token, tr_portal_event_t ok_event,
                            GVariant **results_out) {
    if (results_out) *results_out = NULL;
    /* R6: caller MUST embed handle_token (same token) in options dict;
     * subscription path is derived from it. Missing token = protocol error. */
    if (!handle_token || !handle_token[0]) {
        fprintf(stderr, "[portal-input] PROTOCOL ERROR: %s called without handle_token\n", method);
        tr_portal_raction_t a;
        return rin_feed(in, TR_PE_RESPONSE_ERROR, 2, NULL, &a);
    }
    char *rpath = rin_request_path(in->conn, handle_token);
    uint32_t code = 2;
    GVariant *results = NULL;
    bool ok = rin_call_wait(in, method, params, rpath, &code, &results);
    g_free(rpath);
    if (results_out && results) { *results_out = results; results = NULL; }
    if (results) g_variant_unref(results);
    if (!ok) {
        fprintf(stderr, "[portal-input] PROTOCOL ERROR: no Response for %s within consent window (handle_token mismatch or portal drop)\n", method);
        tr_portal_raction_t a; return rin_feed(in, TR_PE_DBUS_ERROR, 2, NULL, &a);
    }
    if (code == 1) { tr_portal_raction_t a; return rin_feed(in, TR_PE_RESPONSE_CANCEL, 1, NULL, &a); }
    if (code != 0) { tr_portal_raction_t a; return rin_feed(in, TR_PE_RESPONSE_ERROR, code, NULL, &a); }
    tr_portal_raction_t a;
    return rin_feed(in, ok_event, 0, NULL, &a);
}

static bool rin_do_select_devices(tr_portal_input_t *in) {
    char *token = rin_token();
    GVariantBuilder opt;
    g_variant_builder_init(&opt, G_VARIANT_TYPE("a{sv}"));
    /* device types: 1=keyboard, 2=pointer, 4=touch */
    g_variant_builder_add(&opt, "{sv}", "available_device_types", g_variant_new_uint32(1u | 2u));
    g_variant_builder_add(&opt, "{sv}", "handle_token", g_variant_new_string(token));
    GVariant *params = g_variant_new("(oa{sv})", in->session_handle, &opt);
    g_variant_builder_clear(&opt);
    bool r = rin_call_simple(in, "SelectDevices", params, token, TR_PE_SELECT_OK, NULL);
    g_variant_unref(params);
    g_free(token);
    return r;
}

static bool rin_do_start(tr_portal_input_t *in) {
    char *token = rin_token();
    char tok_in[256];
    bool use_token = false;
    pthread_mutex_lock(&in->mu);
    snprintf(tok_in, sizeof(tok_in), "%s", in->fsm.token_in);
    use_token = in->fsm.has_token_in && !in->fsm.token_fallback_used && tok_in[0] != '\0';
    pthread_mutex_unlock(&in->mu);
    GVariantBuilder opt;
    g_variant_builder_init(&opt, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opt, "{sv}", "handle_token", g_variant_new_string(token));
    if (use_token) {
        /* VERIFY (P1/P7): restore_token key placement for RemoteDesktop
         * Start options must be confirmed against gir on real desktop. */
        g_variant_builder_add(&opt, "{sv}", "restore_token", g_variant_new_string(tok_in));
    }
    GVariant *params = g_variant_new("(oosa{sv})", in->session_handle, "", &opt);
    g_variant_builder_clear(&opt);
    GVariant *results = NULL;
    bool r = rin_call_simple(in, "Start", params, token, TR_PE_START_OK, &results);
    g_variant_unref(params);
    g_free(token);
    if (r && results) {
        const char *newtok = NULL;
        g_variant_lookup(results, "restore_token", "&s", &newtok);
        if (newtok && newtok[0]) {
            char sc_old[256], rd_old[256];
            tr_portal_token_load(sc_old, sizeof(sc_old), rd_old, sizeof(rd_old));
            if (tr_portal_token_save(sc_old, newtok)) {
                fprintf(stderr, "[portal-input] restore token persisted (0600 store, value not logged)\n");
            } else {
                fprintf(stderr, "[portal-input] WARN: restore token persist failed\n");
            }
        }
    }
    if (results) g_variant_unref(results);
    return r;
}

static void rin_fail_closed_no_node(tr_portal_input_t *in) {
    if (!in->logged_no_node) {
        in->logged_no_node = true;
        fprintf(stderr, "[portal-input] FAIL-CLOSED: no screencast node_id bound; Notify dropped (bind via host capture session)\n");
    }
}

static uint32_t rin_bound_node(tr_portal_input_t *in) {
    return atomic_load(&in->stream_node_id);
}

static void rin_notify(tr_portal_input_t *in, const char *method, GVariant *params) {
    /* Fire-and-forget async (no reply callback): mouse-move rate must not block. */
    g_dbus_connection_call(in->conn, TR_PORTAL_BUS_NAME, TR_PORTAL_OBJECT_PATH,
                           TR_PORTAL_REMOTE_DESK, method, params, NULL,
                           G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

void *tr_portal_input_create_impl(const char *screencast_session_handle) {
    tr_portal_input_t *in = (tr_portal_input_t *)calloc(1, sizeof(*in));
    if (!in) return NULL;
    pthread_mutex_init(&in->mu, NULL);
    atomic_init(&in->stream_node_id, 0);
    {
        char sc_tok[256], rd_tok[256];
        sc_tok[0] = '\0'; rd_tok[0] = '\0';
        (void)tr_portal_token_load(sc_tok, sizeof(sc_tok), rd_tok, sizeof(rd_tok));
        tr_portal_rfsm_init_with_token(&in->fsm, rd_tok[0] ? rd_tok : NULL);
    }
    if (screencast_session_handle) {
        snprintf(in->screencast_session, sizeof(in->screencast_session), "%s", screencast_session_handle);
    }
    GError *err = NULL;
    in->conn = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (!in->conn) {
        fprintf(stderr, "[portal-input] session bus unavailable: %s\n", err ? err->message : "?");
        if (err) g_error_free(err);
        tr_portal_input_destroy_impl(in);
        return NULL;
    }
    {
        uint32_t rd_ver = 0;
        if (!tr_portal_read_iface_version(in->conn, TR_PORTAL_REMOTE_DESK, &rd_ver) || rd_ver < 1) {
            fprintf(stderr, "[portal-input] PROTOCOL ERROR: RemoteDesktop version=%u (<1 required)\n", rd_ver);
            tr_portal_input_destroy_impl(in);
            return NULL;
        }
        fprintf(stderr, "[portal-input] RemoteDesktop version=%u (ReadVersion ok)\n", rd_ver);
    }
    if (!rin_do_create(in) || !rin_do_select_devices(in) || !rin_do_start(in)) {
        fprintf(stderr, "[portal-input] RemoteDesktop session establishment failed (state=%d)\n", (int)in->fsm.state);
        tr_portal_input_destroy_impl(in);
        return NULL;
    }
    return in;
}

void tr_portal_input_destroy_impl(void *impl) {
    tr_portal_input_t *in = (tr_portal_input_t *)impl;
    if (!in) return;
    tr_portal_input_release_all(in);
    if (in->conn && in->session_handle[0]) {
        GError *err = NULL;
        GVariant *reply = g_dbus_connection_call_sync(
            in->conn, TR_PORTAL_BUS_NAME, TR_PORTAL_OBJECT_PATH, TR_PORTAL_REMOTE_DESK,
            "Close", g_variant_new("(o)", in->session_handle), NULL,
            G_DBUS_CALL_FLAGS_NONE, 2000, NULL, &err);
        if (reply) g_variant_unref(reply);
        if (err) g_error_free(err);
    }
    if (in->conn) g_object_unref(in->conn);
    pthread_mutex_destroy(&in->mu);
    free(in);
}

void tr_portal_input_mouse_move(void *impl, double norm_x, double norm_y, uint32_t stream_node_id) {
    tr_portal_input_t *in = (tr_portal_input_t *)impl;
    if (!in || !in->conn || !in->session_handle[0]) return;
    if (!(norm_x >= 0.0 && norm_x <= 1.0)) norm_x = 0.0;
    if (!(norm_y >= 0.0 && norm_y <= 1.0)) norm_y = 0.0;
    uint32_t node = tr_portal_resolve_node(stream_node_id, rin_bound_node(in));
    if (node == 0) { rin_fail_closed_no_node(in); return; }
    GVariant *params = g_variant_new("(o@a{sv}udd)", in->session_handle, rin_empty_dict(), node, norm_x, norm_y);
    rin_notify(in, "NotifyPointerMotionAbsolute", params);
}

void tr_portal_input_mouse_button(void *impl, uint32_t button_index, bool down, uint32_t stream_node_id) {
    tr_portal_input_t *in = (tr_portal_input_t *)impl;
    if (!in || !in->conn || !in->session_handle[0] || button_index > 4u) return;
    static const uint32_t k_btn[5] = { 1, 2, 3, 8, 9 }; /* DOM idx -> portal button (evdev BTN_*: L/M/R/SIDE/EXTRA map 0x110..) */
    uint32_t node = tr_portal_resolve_node(stream_node_id, rin_bound_node(in));
    if (down) in->held_buttons |= (1u << button_index);
    else in->held_buttons &= ~(1u << button_index);
    if (node == 0) { rin_fail_closed_no_node(in); return; }
    GVariant *params = g_variant_new("(o@a{sv}uuu)", in->session_handle, rin_empty_dict(), node,
                                     k_btn[button_index], down ? 1u : 0u);
    rin_notify(in, "NotifyPointerButton", params);
}

void tr_portal_input_mouse_wheel(void *impl, double dx, double dy, uint32_t stream_node_id) {
    tr_portal_input_t *in = (tr_portal_input_t *)impl;
    if (!in || !in->conn || !in->session_handle[0]) return;
    uint32_t node = tr_portal_resolve_node(stream_node_id, rin_bound_node(in));
    if (node == 0) { rin_fail_closed_no_node(in); return; }
    GVariant *params = g_variant_new("(o@a{sv}udd)", in->session_handle, rin_empty_dict(), node, dx, dy);
    rin_notify(in, "NotifyPointerAxis", params);
}

void tr_portal_input_key(void *impl, uint32_t evdev_keycode, bool down) {
    tr_portal_input_t *in = (tr_portal_input_t *)impl;
    if (!in || !in->conn || !in->session_handle[0] || evdev_keycode == 0 || evdev_keycode >= 256u) return;
    in->pressed_evdev[evdev_keycode] = down;
    uint32_t node = rin_bound_node(in);
    if (node == 0) { rin_fail_closed_no_node(in); return; }
    GVariant *params = g_variant_new("(o@a{sv}uuu)", in->session_handle, rin_empty_dict(),
                                     node, evdev_keycode, down ? 1u : 0u);
    rin_notify(in, "NotifyKeyboardKeycode", params);
}

void tr_portal_input_release_all(void *impl) {
    tr_portal_input_t *in = (tr_portal_input_t *)impl;
    if (!in || !in->conn) return;
    for (uint32_t i = 0; i <= 4u; i++) {
        if (in->held_buttons & (1u << i)) tr_portal_input_mouse_button(in, i, false, rin_bound_node(in));
    }
    for (uint32_t k = 1; k < 256u; k++) {
        if (in->pressed_evdev[k]) tr_portal_input_key(in, k, false);
    }
}

void tr_portal_input_set_node_id(void *impl, uint32_t node_id) {
    tr_portal_input_t *in = (tr_portal_input_t *)impl;
    if (!in) return;
    atomic_store(&in->stream_node_id, node_id);
    if (node_id != 0) {
        fprintf(stderr, "[portal-input] bound screencast node_id=%u\n", node_id);
    }
}
