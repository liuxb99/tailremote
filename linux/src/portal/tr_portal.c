#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/*
 * Portal ScreenCast capture transport (R3). GIO D-Bus + PipeWire.
 * Call order mirrors REPORT-R2 §4.1; sequencing decisions live in the pure
 * FSM (tr_portal_fsm.c) so this file is transport-only.
 * Runtime: BLOCKED on this host (no session bus / portal service).
 * Verified here: compile (-Werror build) + FSM unit test with mock responses.
 */
#include "tr_portal_internal.h"
#include "portal/tr_portal_token_store.h"
#include "tr_portal.h"

#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define TR_PORTAL_OBJECT_PATH "/org/freedesktop/portal/desktop"
#define TR_PORTAL_CALL_TIMEOUT_MS 30000
#define TR_PORTAL_CONSENT_TIMEOUT_MS 120000

typedef struct tr_portal_cap {
    char display_hint[64];
    int target_fps;
    tr_frame_cb on_frame;
    tr_cursor_cb on_cursor;
    void *userdata;

    pthread_t thread;
    bool started;
    atomic_bool stop_req;
    atomic_bool settle_req;

    pthread_mutex_t fsm_mu;
    tr_portal_fsm_t fsm;

    GDBusConnection *conn;
    int pw_fd; /* fd from OpenPipeWireRemote (kept for diagnostics; stream targets node id) */

    struct pw_thread_loop *pw_loop;
    struct pw_stream *stream;
    struct spa_hook stream_hook;
    atomic_bool pw_first_frame;

    /* negotiated format (written in param_changed, read in process) */
    atomic_int fmt_spa;
    int width, height;
    _Atomic uint32_t node_id_atomic;   /* R6: host-readable bound node (0 = unbound) */
    int64_t cur_modifier;              /* pw-loop thread only */
    bool modifier_unspecified;         /* pw-loop thread only: no modifier negotiated */
    bool logged_dmabuf_drop;           /* pw-loop thread only */
} tr_portal_cap_t;

/* ---------------- D-Bus helpers ---------------- */

typedef struct {
    GMainLoop *loop;
    uint32_t code;
    GVariant *results; /* owned ref when got */
    bool got;
    bool timed_out;
} resp_wait_t;

static gboolean resp_timeout_cb(void *ud) {
    resp_wait_t *w = (resp_wait_t *)ud;
    w->timed_out = true;
    if (w->loop) g_main_loop_quit(w->loop);
    return G_SOURCE_REMOVE;
}

static void on_portal_response(GDBusConnection *conn, const gchar *sender,
                               const gchar *path, const gchar *iface,
                               const gchar *signal, GVariant *params, void *ud) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)signal;
    resp_wait_t *w = (resp_wait_t *)ud;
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

static char *build_request_path(GDBusConnection *conn, const char *handle_token) {
    char sender_token[128];
    tr_portal_sanitize_sender_token(g_dbus_connection_get_unique_name(conn),
                                    sender_token, sizeof(sender_token));
    return g_strdup_printf("/org/freedesktop/portal/desktop/request/%s/%s", sender_token, handle_token);
}

/* ReadVersion (R6): query interface "version" property via Properties.Get.
 * Missing/unreadable version is a PROTOCOL ERROR (logged, fail-closed). */
bool tr_portal_read_iface_version(GDBusConnection *conn, const char *iface, uint32_t *ver_out) {
    GError *err = NULL;
    GVariant *reply = g_dbus_connection_call_sync(
        conn, TR_PORTAL_BUS_NAME, TR_PORTAL_OBJECT_PATH,
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", iface, "version"), g_variant_type_new("(v)"),
        G_DBUS_CALL_FLAGS_NONE, 10000, NULL, &err);
    if (!reply) {
        fprintf(stderr, "[portal] PROTOCOL ERROR: cannot read %s version property: %s\n",
                iface, err ? err->message : "unknown error");
        if (err) g_error_free(err);
        return false;
    }
    uint32_t ver = 0;
    GVariant *inner = NULL;
    if (g_variant_is_of_type(reply, G_VARIANT_TYPE("(v)"))) {
        g_variant_get(reply, "(@v)", &inner);
    }
    if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE("u"))) {
        g_variant_get(inner, "u", &ver);
    }
    if (inner) g_variant_unref(inner);
    g_variant_unref(reply);
    if (ver == 0) {
        fprintf(stderr, "[portal] PROTOCOL ERROR: %s version property missing/zero (ReadVersion failed)\n", iface);
        return false;
    }
    if (ver_out) *ver_out = ver;
    return true;
}

static char *make_handle_token(void) {
    static atomic_uint counter = 1;
    unsigned int n = atomic_fetch_add(&counter, 1);
    return g_strdup_printf("tr%u_%u", (unsigned)getpid(), n);
}

/*
 * Call a portal method that completes via Request.Response.
 * Subscribes to the Response signal BEFORE the call (portal contract),
 * then waits on a GMainLoop until the response arrives or timeout.
 * Returns true if a Response was received (code/results filled; caller unrefs results).
 */
static bool portal_call_wait_response(tr_portal_cap_t *cap, const char *iface,
                                      const char *method, GVariant *params,
                                      const char *request_path,
                                      uint32_t *code_out, GVariant **results_out) {
    resp_wait_t w;
    memset(&w, 0, sizeof(w));
    w.loop = g_main_loop_new(NULL, FALSE);
    guint sub = g_dbus_connection_signal_subscribe(
        cap->conn, TR_PORTAL_BUS_NAME, TR_PORTAL_REQUEST_IFACE, "Response",
        request_path, NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_portal_response, &w, NULL);
    guint timer = g_timeout_add(TR_PORTAL_CONSENT_TIMEOUT_MS, resp_timeout_cb, &w);

    GError *err = NULL;
    GVariant *reply = g_dbus_connection_call_sync(
        cap->conn, TR_PORTAL_BUS_NAME, TR_PORTAL_OBJECT_PATH, iface, method,
        params, NULL, G_DBUS_CALL_FLAGS_NONE, TR_PORTAL_CALL_TIMEOUT_MS, NULL, &err);
    bool call_ok = (reply != NULL);
    if (reply) g_variant_unref(reply);
    if (err) {
        fprintf(stderr, "[portal] %s call failed: %s\n", method, err->message);
        g_error_free(err);
    }

    if (call_ok) g_main_loop_run(w.loop);
    g_source_remove(timer);
    g_dbus_connection_signal_unsubscribe(cap->conn, sub);
    g_main_loop_unref(w.loop);

    if (!call_ok || w.timed_out || !w.got) {
        if (w.results) g_variant_unref(w.results);
        return false;
    }
    *code_out = w.code;
    *results_out = w.results; /* owned by caller */
    return true;
}

static GVariant *dict_empty(void) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    return g_variant_builder_end(&b);
}

static void feed_event(tr_portal_cap_t *cap, const tr_portal_event_t_in *ev, tr_portal_action_t *act_out) {
    pthread_mutex_lock(&cap->fsm_mu);
    *act_out = tr_portal_fsm_handle(&cap->fsm, ev);
    pthread_mutex_unlock(&cap->fsm_mu);
}

/* Parse Start Response streams a(uua{sv}); take first stream. */
static bool parse_streams(GVariant *results, uint32_t *node_out, int *w_out, int *h_out,
                          char *token_out, size_t token_cap) {
    if (!results) return false;
    GVariant *streams = g_variant_lookup_value(results, "streams", NULL);
    if (!streams) return false;
    bool ok = false;
    GVariantIter it;
    g_variant_iter_init(&it, streams);
    GVariant *child;
    while ((child = g_variant_iter_next_value(&it)) != NULL) {
        uint32_t node = 0;
        GVariant *props = NULL;
        if (g_variant_is_of_type(child, G_VARIANT_TYPE("(uua{sv})"))) {
            g_variant_get(child, "(uu@a{sv})", &node, &(uint32_t){0}, &props);
        }
        if (props) {
            gint32 sw = 0, sh = 0;
            GVariant *size_v = g_variant_lookup_value(props, "size", NULL);
            if (size_v && g_variant_is_of_type(size_v, G_VARIANT_TYPE("(ii)"))) {
                g_variant_get(size_v, "(ii)", &sw, &sh);
            }
            if (size_v) g_variant_unref(size_v);
            const char *tok = NULL;
            g_variant_lookup(props, "restore_token", "&s", &tok);
            if (node != 0 && sw > 0 && sh > 0) {
                *node_out = node; *w_out = sw; *h_out = sh;
                if (tok) snprintf(token_out, token_cap, "%s", tok);
                ok = true;
            }
            g_variant_unref(props);
        }
        g_variant_unref(child);
        if (ok) break;
    }
    g_variant_unref(streams);
    return ok;
}

/* ---------------- PipeWire ---------------- */

static pthread_once_t g_pw_once = PTHREAD_ONCE_INIT;
static void pw_init_once(void) { pw_init(NULL, NULL); }

static uint64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
}

static uint32_t spa_fmt_to_drm(enum spa_video_format f) {
    switch (f) {
    case SPA_VIDEO_FORMAT_BGRx: return (uint32_t)'X' | ((uint32_t)'B' << 8) | ((uint32_t)'2' << 16) | ((uint32_t)'3' << 24);
    case SPA_VIDEO_FORMAT_BGRA: return (uint32_t)'A' | ((uint32_t)'B' << 8) | ((uint32_t)'2' << 16) | ((uint32_t)'4' << 24);
    case SPA_VIDEO_FORMAT_RGBx: return (uint32_t)'X' | ((uint32_t)'R' << 8) | ((uint32_t)'2' << 16) | ((uint32_t)'4' << 24);
    case SPA_VIDEO_FORMAT_RGBA: return (uint32_t)'A' | ((uint32_t)'R' << 8) | ((uint32_t)'2' << 16) | ((uint32_t)'4' << 24);
    case SPA_VIDEO_FORMAT_NV12: return (uint32_t)'N' | ((uint32_t)'V' << 8) | ((uint32_t)'1' << 16) | ((uint32_t)'2' << 24);
    default: return 0;
    }
}

static bool fmt_is_preferred(enum spa_video_format f, int *rank) {
    switch (f) {
    case SPA_VIDEO_FORMAT_BGRx: *rank = 0; return true;
    case SPA_VIDEO_FORMAT_BGRA: *rank = 1; return true;
    case SPA_VIDEO_FORMAT_RGBx: *rank = 2; return true;
    case SPA_VIDEO_FORMAT_RGBA: *rank = 3; return true;
    default: return false;
    }
}

/* Decide a format from an EnumFormat pod (Id or Choice-of-Id/MediaSubtype).
 * Prototype scope: handles plain Id and Choice pods of Ids; else no choice. */
static size_t collect_pod_ids(const struct spa_pod *val, uint32_t *out, size_t cap) {
    if (!val) return 0;
    if (val->type == SPA_TYPE_Id) {
        uint32_t v = 0;
        if (spa_pod_get_id(val, &v) == 0 && cap > 0) { out[0] = v; return 1; }
        return 0;
    }
    uint32_t n_vals = 0, choice = 0;
    const struct spa_pod *cur = spa_pod_get_values(val, &n_vals, &choice);
    (void)choice;
    size_t got = 0;
    for (uint32_t i = 0; cur && i < n_vals && got < cap; i++) {
        if (cur->type == SPA_TYPE_Id) {
            uint32_t v = 0;
            if (spa_pod_get_id(cur, &v) == 0) out[got++] = v;
        }
        cur = (const struct spa_pod *)spa_pod_next(cur);
    }
    return got;
}

static size_t collect_pod_longs(const struct spa_pod *val, int64_t *out, size_t cap) {
    if (!val) return 0;
    if (val->type == SPA_TYPE_Long) {
        int64_t v = 0;
        if (spa_pod_get_long(val, &v) == 0 && cap > 0) { out[0] = v; return 1; }
        return 0;
    }
    if (val->type == SPA_TYPE_Int) {
        int32_t v = 0;
        if (spa_pod_get_int(val, &v) == 0 && cap > 0) { out[0] = v; return 1; }
        return 0;
    }
    uint32_t n_vals = 0, choice = 0;
    const struct spa_pod *cur = spa_pod_get_values(val, &n_vals, &choice);
    (void)choice;
    size_t got = 0;
    for (uint32_t i = 0; cur && i < n_vals && got < cap; i++) {
        if (cur->type == SPA_TYPE_Long) {
            int64_t v = 0;
            if (spa_pod_get_long(cur, &v) == 0) out[got++] = v;
        } else if (cur->type == SPA_TYPE_Int) {
            int32_t v = 0;
            if (spa_pod_get_int(cur, &v) == 0) out[got++] = v;
        }
        cur = (const struct spa_pod *)spa_pod_next(cur);
    }
    return got;
}

static int spa_format_rank_cb(uint32_t format_id, void *ud) {
    (void)ud;
    int rank = 1000;
    return fmt_is_preferred((enum spa_video_format)format_id, &rank) ? rank : 1000;
}

/* R6: parse EnumFormat offers (formats x modifiers), log the full modifier
 * list, choose via pure helper, and record the negotiated modifier state.
 * Modifier-unspecified offers are usable only when no explicit-modifier
 * offer exists (SHM-only path); DMA-BUF frames are then rejected in process. */
static bool enum_negotiate_format(tr_portal_cap_t *cap, const struct spa_pod *pod,
                                  struct spa_video_info_raw *want_out) {
    const struct spa_pod_prop *fprop = spa_pod_find_prop(pod, NULL, SPA_FORMAT_VIDEO_format);
    if (!fprop) return false;
    uint32_t fmts[16];
    size_t nfmts = collect_pod_ids(&fprop->value, fmts, 16);
    if (nfmts == 0) return false;
    const struct spa_pod_prop *mprop = spa_pod_find_prop(pod, NULL, SPA_FORMAT_VIDEO_modifier);
    int64_t mods[16];
    size_t nmods = 0;
    bool has_mod_prop = (mprop != NULL);
    if (has_mod_prop) nmods = collect_pod_longs(&mprop->value, mods, 16);

    tr_portal_offer_t offers[64];
    size_t noff = 0;
    for (size_t i = 0; i < nfmts; i++) {
        if (has_mod_prop && nmods > 0) {
            for (size_t j = 0; j < nmods && noff < 64; j++) {
                offers[noff].format_id = fmts[i];
                offers[noff].modifier = mods[j];
                offers[noff].has_modifier = true;
                noff++;
            }
        } else if (noff < 64) {
            offers[noff].format_id = fmts[i];
            offers[noff].modifier = 0;
            offers[noff].has_modifier = false;
            noff++;
        }
    }
    fprintf(stderr, "[portal] EnumFormat offers=%zu (modifiers:", noff);
    if (has_mod_prop) {
        for (size_t j = 0; j < nmods; j++) fprintf(stderr, " 0x%llx", (unsigned long long)mods[j]);
    } else {
        fprintf(stderr, " <none: modifier unspecified>");
    }
    fprintf(stderr, " )\n");

    size_t chosen_idx = 0;
    if (!tr_portal_choose_offer(offers, noff, spa_format_rank_cb, NULL, &chosen_idx)) {
        fprintf(stderr, "[portal] PROTOCOL: no acceptable EnumFormat offer "
                        "(formats unsupported or modifier policy unsatisfiable)\n");
        return false;
    }
    const tr_portal_offer_t *ch = &offers[chosen_idx];
    cap->cur_modifier = ch->modifier;
    cap->modifier_unspecified = !ch->has_modifier;
    fprintf(stderr, "[portal] EnumFormat chosen fmt=%u modifier=0x%llx explicit=%d\n",
            ch->format_id, (unsigned long long)ch->modifier, ch->has_modifier ? 1 : 0);
    if (want_out) {
        memset(want_out, 0, sizeof(*want_out));
        want_out->format = (enum spa_video_format)ch->format_id;
        want_out->size.width = (uint32_t)(cap->width > 0 ? cap->width : 1920);
        want_out->size.height = (uint32_t)(cap->height > 0 ? cap->height : 1080);
        want_out->framerate.num = (uint32_t)(cap->target_fps > 0 ? cap->target_fps : 60);
        want_out->framerate.denom = 1;
        if (ch->has_modifier) {
            want_out->flags = SPA_VIDEO_FLAG_MODIFIER;
            want_out->modifier = (uint64_t)ch->modifier;
        }
    }
    return true;
}

static void on_param_changed(void *data, uint32_t id, const struct spa_pod *param) {
    tr_portal_cap_t *cap = (tr_portal_cap_t *)data;
    if (!param) return;
    if (id == SPA_PARAM_EnumFormat) {
        struct spa_video_info_raw want;
        if (!enum_negotiate_format(cap, param, &want)) return;
        char buf[1024];
        struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
        const struct spa_pod *pod = spa_format_video_raw_build(&b, SPA_PARAM_Format, &want);
        if (pod) pw_stream_set_param(cap->stream, SPA_PARAM_Format, pod);
    } else if (id == SPA_PARAM_Format) {
        struct spa_video_info_raw info;
        if (spa_format_video_raw_parse(param, &info) == 0) {
            atomic_store(&cap->fmt_spa, (int)info.format);
            cap->width = (int)info.size.width;
            cap->height = (int)info.size.height;
            if (info.flags & SPA_VIDEO_FLAG_MODIFIER) {
                cap->cur_modifier = (int64_t)info.modifier;
                cap->modifier_unspecified = false;
            }
        }
    }
}

static void on_state_changed(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error) {
    (void)data; (void)old; (void)state; (void)error;
}

static void on_process(void *data) {
    tr_portal_cap_t *cap = (tr_portal_cap_t *)data;
    struct pw_buffer *buf = pw_stream_dequeue_buffer(cap->stream);
    if (!buf) return;
    struct spa_buffer *sb = buf->buffer;
    if (sb && sb->n_datas > 0 && cap->on_frame && cap->width > 0 && cap->height > 0) {
        struct spa_data *d = &sb->datas[0];
        struct spa_chunk *chunk = d->chunk;
        enum spa_video_format fmt = (enum spa_video_format)atomic_load(&cap->fmt_spa);
        uint32_t drm = spa_fmt_to_drm(fmt);
        bool settle = atomic_exchange(&cap->settle_req, false);
        uint32_t stride = 0;
        if (chunk && chunk->size > 0 && drm != 0 &&
            tr_portal_frame_stride((uint32_t)cap->width, (uint32_t)cap->height,
                                   chunk->size, &stride)) {
            tr_frame_t f;
            memset(&f, 0, sizeof(f));
            f.width = (uint32_t)cap->width;
            f.height = (uint32_t)cap->height;
            f.stride = stride; /* per-plane guarded (R6): chunk/height or w*4 */
            f.drm_format = drm;
            f.drm_modifier = (uint64_t)cap->cur_modifier;
            f.pts_us = (int64_t)mono_us();
            f.is_settle = settle;
            f.y_invert = false;
            void *mapped = NULL;
            if (d->type == SPA_DATA_DmaBuf) {
                /* R6 fail-closed: negotiated modifier unspecified -> DMA-BUF
                 * frames are dropped (unknown tiling cannot be imported). */
                if (cap->modifier_unspecified) {
                    if (!cap->logged_dmabuf_drop) {
                        cap->logged_dmabuf_drop = true;
                        fprintf(stderr, "[portal] DROP dmabuf frame: modifier unspecified in negotiation (SHM required)\n");
                    }
                    goto queue;
                }
                f.is_dmabuf = true;
                f.dmabuf_fd = (int)d->fd;
                f.shm_data = NULL;
            } else if (d->type == SPA_DATA_MemFd || d->type == SPA_DATA_MemPtr) {
                const uint8_t *ptr = (const uint8_t *)d->data;
                size_t map_size = (size_t)chunk->offset + (size_t)chunk->size;
                if (!ptr && d->fd >= 0) {
                    mapped = mmap(NULL, map_size, PROT_READ, MAP_SHARED, (int)d->fd, 0);
                    if (mapped != MAP_FAILED) ptr = (const uint8_t *)mapped + chunk->offset;
                    else mapped = NULL;
                } else if (ptr) {
                    ptr += chunk->offset;
                }
                if (ptr) {
                    f.is_dmabuf = false;
                    f.dmabuf_fd = -1;
                    f.shm_data = ptr;
                    f.shm_size = chunk->size;
                    cap->on_frame(&f, cap->userdata);
                    if (!atomic_exchange(&cap->pw_first_frame, true)) {
                        tr_portal_event_t_in ev2;
                        memset(&ev2, 0, sizeof(ev2));
                        ev2.type = TR_PE_PW_FIRST_FRAME;
                        tr_portal_action_t act2;
                        feed_event(cap, &ev2, &act2);
                    }
                }
                if (mapped) munmap(mapped, map_size);
                goto queue;
            } else {
                goto queue;
            }
            cap->on_frame(&f, cap->userdata);
            if (!atomic_exchange(&cap->pw_first_frame, true)) {
                tr_portal_event_t_in ev;
                memset(&ev, 0, sizeof(ev));
                ev.type = TR_PE_PW_FIRST_FRAME;
                tr_portal_action_t act;
                feed_event(cap, &ev, &act);
            }
        }
    }
queue:
    pw_stream_queue_buffer(cap->stream, buf);
}

/* ---------------- session establishment (capture thread) ---------------- */

static bool portal_fail_event(tr_portal_cap_t *cap, tr_portal_event_t type, uint32_t code) {
    tr_portal_event_t_in ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.response_code = code;
    tr_portal_action_t act;
    feed_event(cap, &ev, &act);
    return false;
}

static bool do_create_session(tr_portal_cap_t *cap) {
    char *token = make_handle_token();
    char *spath = build_request_path(cap->conn, token);
    GVariantBuilder opt;
    g_variant_builder_init(&opt, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opt, "{sv}", "session_handle_token", g_variant_new_string(token));
    g_variant_builder_add(&opt, "{sv}", "handle_token", g_variant_new_string(token));
    GVariant *params = g_variant_new("(a{sv})", &opt);
    g_variant_builder_clear(&opt);

    /* Method reply carries session_handle directly; Response confirms.
     * Prototype: subscribe+wait response, take handle from method reply capture
     * via a second sync call pattern is avoided — use Response results. */
    uint32_t code = 2;
    GVariant *results = NULL;
    /* Capture method reply by intercepting: issue call, then wait response. */
    /* (portal_call_wait_response consumes its own reply; session handle then
     *  comes from Response results["session_handle"] per API v2.) */
    bool ok = portal_call_wait_response(cap, TR_PORTAL_SCREENCAST, "CreateSession", params, spath, &code, &results);
    g_variant_unref(params);
    g_free(token); g_free(spath);
    if (!ok) return portal_fail_event(cap, TR_PE_DBUS_ERROR, 2);
    if (code == 1) { if (results) g_variant_unref(results); return portal_fail_event(cap, TR_PE_RESPONSE_CANCEL, 1); }
    if (code != 0) { if (results) g_variant_unref(results); return portal_fail_event(cap, TR_PE_RESPONSE_ERROR, code); }
    const char *handle = NULL;
    if (results) g_variant_lookup(results, "session_handle", "&o", &handle);
    char handle_copy[256];
    snprintf(handle_copy, sizeof(handle_copy), "%s", handle ? handle : "");
    if (results) g_variant_unref(results);
    if (!handle_copy[0]) return portal_fail_event(cap, TR_PE_DBUS_ERROR, 2);
    tr_portal_event_t_in ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = TR_PE_SESSION_CREATED;
    ev.str_arg = handle_copy;
    tr_portal_action_t act;
    feed_event(cap, &ev, &act);
    (void)act;
    return cap->fsm.state == TR_PF_SESSION_CREATED;
}

static bool do_select_sources(tr_portal_cap_t *cap) {
    char session[256];
    char tok_in[256];
    bool use_token = false;
    pthread_mutex_lock(&cap->fsm_mu);
    snprintf(session, sizeof(session), "%s", cap->fsm.session_handle);
    snprintf(tok_in, sizeof(tok_in), "%s", cap->fsm.token_in);
    use_token = cap->fsm.has_token_in && !cap->fsm.token_fallback_used && tok_in[0] != '\0';
    pthread_mutex_unlock(&cap->fsm_mu);
    char *token = make_handle_token();
    char *rpath = build_request_path(cap->conn, token);
    GVariantBuilder opt;
    g_variant_builder_init(&opt, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opt, "{sv}", "types", g_variant_new_uint32(TR_PORTAL_SOURCE_MONITOR));
    g_variant_builder_add(&opt, "{sv}", "multiple", g_variant_new_boolean(FALSE));
    g_variant_builder_add(&opt, "{sv}", "cursor_mode",
                          g_variant_new_uint32(TR_PORTAL_CURSOR_HIDDEN | TR_PORTAL_CURSOR_METADATA));
    if (use_token) {
        g_variant_builder_add(&opt, "{sv}", "restore_token", g_variant_new_string(tok_in));
    }
    g_variant_builder_add(&opt, "{sv}", "handle_token", g_variant_new_string(token));
    GVariant *params = g_variant_new("(oa{sv})", session, &opt);
    g_variant_builder_clear(&opt);
    uint32_t code = 2;
    GVariant *results = NULL;
    bool ok = portal_call_wait_response(cap, TR_PORTAL_SCREENCAST, "SelectSources", params, rpath, &code, &results);
    g_variant_unref(params);
    g_free(token); g_free(rpath);
    if (results) g_variant_unref(results);
    if (!ok) return portal_fail_event(cap, TR_PE_DBUS_ERROR, 2);
    if (code == 1) return portal_fail_event(cap, TR_PE_RESPONSE_CANCEL, 1);
    if (code != 0) return portal_fail_event(cap, TR_PE_RESPONSE_ERROR, code);
    tr_portal_event_t_in ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = TR_PE_SELECT_OK;
    ev.response_code = 0;
    tr_portal_action_t act;
    feed_event(cap, &ev, &act);
    return cap->fsm.state == TR_PF_SOURCES_SELECTED;
}

static bool do_start(tr_portal_cap_t *cap) {
    pthread_mutex_lock(&cap->fsm_mu);
    char session[256];
    snprintf(session, sizeof(session), "%s", cap->fsm.session_handle);
    pthread_mutex_unlock(&cap->fsm_mu);
    char *token = make_handle_token();
    char *rpath = build_request_path(cap->conn, token);
    GVariantBuilder opt;
    g_variant_builder_init(&opt, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&opt, "{sv}", "handle_token", g_variant_new_string(token));
    /* Start signature: (o session_handle, o parent_window, a{sv} options) */
    GVariant *full = g_variant_new("(oosa{sv})", session, "", &opt);
    g_variant_builder_clear(&opt);
    uint32_t code = 2;
    GVariant *results = NULL;
    bool ok = portal_call_wait_response(cap, TR_PORTAL_SCREENCAST, "Start", full, rpath, &code, &results);
    g_variant_unref(full);
    g_free(token); g_free(rpath);
    if (!ok) { if (results) g_variant_unref(results); return portal_fail_event(cap, TR_PE_DBUS_ERROR, 2); }
    if (code == 1) { if (results) g_variant_unref(results); return portal_fail_event(cap, TR_PE_RESPONSE_CANCEL, 1); }
    if (code != 0) { if (results) g_variant_unref(results); return portal_fail_event(cap, TR_PE_RESPONSE_ERROR, code); }
    uint32_t node = 0;
    int sw = 0, sh = 0;
    char tok[256];
    tok[0] = '\0';
    bool parsed = parse_streams(results, &node, &sw, &sh, tok, sizeof(tok));
    if (results) g_variant_unref(results);
    if (!parsed) return portal_fail_event(cap, TR_PE_RESPONSE_ERROR, 2);
    tr_portal_event_t_in ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = TR_PE_START_OK;
    ev.response_code = 0;
    ev.node_id = node;
    ev.width = sw;
    ev.height = sh;
    ev.str_arg = tok[0] ? tok : NULL;
    tr_portal_action_t act;
    feed_event(cap, &ev, &act);
    char newtok[256];
    bool started;
    pthread_mutex_lock(&cap->fsm_mu);
    cap->width = cap->fsm.width;
    cap->height = cap->fsm.height;
    atomic_store(&cap->node_id_atomic, cap->fsm.node_id);
    snprintf(newtok, sizeof(newtok), "%s", cap->fsm.restore_token);
    started = (cap->fsm.state == TR_PF_STARTED);
    pthread_mutex_unlock(&cap->fsm_mu);
    if (newtok[0]) {
        char sc_old[256], rd_old[256];
        tr_portal_token_load(sc_old, sizeof(sc_old), rd_old, sizeof(rd_old));
        if (tr_portal_token_save(newtok, rd_old)) {
            fprintf(stderr, "[portal] restore token persisted (0600 store, value not logged)\n");
        } else {
            fprintf(stderr, "[portal] WARN: restore token persist failed (continuing without reuse)\n");
        }
    }
    return started;
}

static bool do_open_pipewire(tr_portal_cap_t *cap) {
    pthread_mutex_lock(&cap->fsm_mu);
    char session[256];
    snprintf(session, sizeof(session), "%s", cap->fsm.session_handle);
    pthread_mutex_unlock(&cap->fsm_mu);
    GVariant *params = g_variant_new("(oa{sv})", session, dict_empty());
    GError *err = NULL;
    GUnixFDList *fds = NULL;
    GVariant *reply = g_dbus_connection_call_with_unix_fd_list_sync(
        cap->conn, TR_PORTAL_BUS_NAME, TR_PORTAL_OBJECT_PATH, TR_PORTAL_SCREENCAST,
        "OpenPipeWireRemote", params, NULL, G_DBUS_CALL_FLAGS_NONE,
        TR_PORTAL_CALL_TIMEOUT_MS, NULL, &fds, NULL, &err);
    g_variant_unref(params);
    if (!reply) {
        if (err) { fprintf(stderr, "[portal] OpenPipeWireRemote failed: %s\n", err->message); g_error_free(err); }
        if (fds) g_object_unref(fds);
        return portal_fail_event(cap, TR_PE_RESPONSE_ERROR, 2);
    }
    int idx = -1;
    if (g_variant_is_of_type(reply, G_VARIANT_TYPE("(h)"))) g_variant_get(reply, "(h)", &idx);
    if (fds && idx >= 0) {
        cap->pw_fd = g_unix_fd_list_get(fds, idx, NULL);
        if (cap->pw_fd >= 0) cap->pw_fd = dup(cap->pw_fd);
    }
    g_variant_unref(reply);
    if (fds) g_object_unref(fds);
    tr_portal_event_t_in ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = TR_PE_PW_CONNECTED;
    tr_portal_action_t act;
    feed_event(cap, &ev, &act);
    return cap->fsm.state == TR_PF_PW_CONNECTED;
}

static bool do_connect_pw(tr_portal_cap_t *cap) {
    pthread_once(&g_pw_once, pw_init_once);
    cap->pw_loop = pw_thread_loop_new("tailremote-portal", NULL);
    if (!cap->pw_loop) return portal_fail_event(cap, TR_PE_PW_ERROR, 2);
    if (pw_thread_loop_start(cap->pw_loop) != 0) return portal_fail_event(cap, TR_PE_PW_ERROR, 2);
    pw_thread_loop_lock(cap->pw_loop);
    char node_str[32];
    snprintf(node_str, sizeof(node_str), "%u", cap->fsm.node_id);
    struct pw_properties *props = pw_properties_new(NULL, NULL);
    pw_properties_set(props, PW_KEY_MEDIA_TYPE, "Video");
    pw_properties_set(props, PW_KEY_MEDIA_CATEGORY, "Capture");
    pw_properties_set(props, PW_KEY_MEDIA_ROLE, "Camera");
    pw_properties_set(props, PW_KEY_TARGET_OBJECT, node_str);
    static const struct pw_stream_events events = {
        PW_VERSION_STREAM_EVENTS,
        .state_changed = on_state_changed,
        .param_changed = on_param_changed,
        .process = on_process,
    };
    cap->stream = pw_stream_new_simple(pw_thread_loop_get_loop(cap->pw_loop),
                                       "tailremote-portal", props, &events, cap);
    if (!cap->stream) { pw_thread_loop_unlock(cap->pw_loop); return portal_fail_event(cap, TR_PE_PW_ERROR, 2); }
    int rc = pw_stream_connect(cap->stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                               PW_STREAM_FLAG_AUTOCONNECT, NULL, 0);
    pw_thread_loop_unlock(cap->pw_loop);
    if (rc != 0) return portal_fail_event(cap, TR_PE_PW_ERROR, 2);
    return true;
}

static void portal_close_session(tr_portal_cap_t *cap) {
    if (!cap->conn || !cap->fsm.session_handle[0]) return;
    GError *err = NULL;
    GVariant *reply = g_dbus_connection_call_sync(
        cap->conn, TR_PORTAL_BUS_NAME, TR_PORTAL_OBJECT_PATH, TR_PORTAL_SCREENCAST,
        "Close", g_variant_new("(o)", cap->fsm.session_handle), NULL,
        G_DBUS_CALL_FLAGS_NONE, 2000, NULL, &err);
    if (reply) g_variant_unref(reply);
    if (err) g_error_free(err);
}

static void *portal_thread_main(void *arg) {
    tr_portal_cap_t *cap = (tr_portal_cap_t *)arg;
    GError *err = NULL;
    cap->conn = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
    if (!cap->conn) {
        fprintf(stderr, "[portal] session bus unavailable: %s\n", err ? err->message : "?");
        if (err) g_error_free(err);
        portal_fail_event(cap, TR_PE_DBUS_ERROR, 2);
        return NULL;
    }
    {
        uint32_t sc_ver = 0;
        if (!tr_portal_read_iface_version(cap->conn, TR_PORTAL_SCREENCAST, &sc_ver) || sc_ver < 2) {
            fprintf(stderr, "[portal] PROTOCOL ERROR: ScreenCast version=%u (<2 required for streams shape)\n", sc_ver);
            portal_fail_event(cap, TR_PE_DBUS_ERROR, 2);
            goto done;
        }
        fprintf(stderr, "[portal] ScreenCast version=%u (ReadVersion ok)\n", sc_ver);
    }
    if (!do_create_session(cap) || atomic_load(&cap->stop_req)) goto done;
    if (!do_select_sources(cap) || atomic_load(&cap->stop_req)) goto done;
    if (!do_start(cap) || atomic_load(&cap->stop_req)) goto done;
    if (!do_open_pipewire(cap) || atomic_load(&cap->stop_req)) goto done;
    if (!do_connect_pw(cap)) goto done;
    /* PipeWire loop runs its own thread; block here until stop. */
    while (!atomic_load(&cap->stop_req)) {
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 100000000L };
        nanosleep(&ts, NULL);
    }
done:
    if (cap->stream) {
        pw_thread_loop_lock(cap->pw_loop);
        pw_stream_disconnect(cap->stream);
        pw_thread_loop_unlock(cap->pw_loop);
    }
    if (cap->pw_loop) {
        pw_thread_loop_stop(cap->pw_loop);
    }
    if (cap->stream) pw_stream_destroy(cap->stream);
    cap->stream = NULL;
    if (cap->pw_loop) pw_thread_loop_destroy(cap->pw_loop);
    cap->pw_loop = NULL;
    if (cap->pw_fd >= 0) close(cap->pw_fd);
    cap->pw_fd = -1;
    portal_close_session(cap);
    if (cap->conn) { g_object_unref(cap->conn); cap->conn = NULL; }
    return NULL;
}

/* ---------------- public impl API ---------------- */

void *tr_portal_capture_create_impl(const char *display_hint, int target_fps,
                                    tr_frame_cb on_frame, tr_cursor_cb on_cursor,
                                    void *userdata, const char *restore_token) {
    /* R7: restore token drafts into FSM (offered at SelectSources). */
    if (!on_frame) return NULL;
    tr_portal_cap_t *cap = (tr_portal_cap_t *)calloc(1, sizeof(*cap));
    if (!cap) return NULL;
    if (display_hint) snprintf(cap->display_hint, sizeof(cap->display_hint), "%s", display_hint);
    cap->target_fps = target_fps > 0 ? target_fps : 60;
    cap->on_frame = on_frame;
    cap->on_cursor = on_cursor;
    cap->userdata = userdata;
    pthread_mutex_init(&cap->fsm_mu, NULL);
    tr_portal_fsm_init_with_token(&cap->fsm, restore_token);
    atomic_init(&cap->stop_req, false);
    atomic_init(&cap->settle_req, false);
    atomic_init(&cap->pw_first_frame, false);
    atomic_init(&cap->fmt_spa, (int)SPA_VIDEO_FORMAT_UNKNOWN);
    atomic_init(&cap->node_id_atomic, 0);
    cap->pw_fd = -1;
    return cap;
}

void *tr_portal_capture_create(const char *display_hint, int target_fps,
                               bool allow_restore, const char *restore_token,
                               tr_frame_cb on_frame, tr_cursor_cb on_cursor, void *userdata) {
    (void)allow_restore;
    return tr_portal_capture_create_impl(display_hint, target_fps, on_frame, on_cursor, userdata, restore_token);
}

int tr_portal_capture_start_impl(void *impl) {
    tr_portal_cap_t *cap = (tr_portal_cap_t *)impl;
    if (!cap || cap->started) return -1;
    atomic_store(&cap->stop_req, false);
    if (pthread_create(&cap->thread, NULL, portal_thread_main, cap) != 0) return -1;
    cap->started = true;
    return 0;
}

void tr_portal_capture_stop_impl(void *impl) {
    tr_portal_cap_t *cap = (tr_portal_cap_t *)impl;
    if (!cap || !cap->started) return;
    atomic_store(&cap->stop_req, true);
    pthread_join(cap->thread, NULL);
    cap->started = false;
}

void tr_portal_capture_destroy_impl(void *impl) {
    tr_portal_cap_t *cap = (tr_portal_cap_t *)impl;
    if (!cap) return;
    tr_portal_capture_stop_impl(cap);
    pthread_mutex_destroy(&cap->fsm_mu);
    free(cap);
}

void tr_portal_capture_request_settle_impl(void *impl) {
    tr_portal_cap_t *cap = (tr_portal_cap_t *)impl;
    if (cap) atomic_store(&cap->settle_req, true);
}

uint32_t tr_portal_capture_node_id(const void *impl) {
    const tr_portal_cap_t *cap = (const tr_portal_cap_t *)impl;
    return cap ? atomic_load(&cap->node_id_atomic) : 0;
}

const char *tr_portal_capture_restore_token(const void *impl) {
    const tr_portal_cap_t *cap = (const tr_portal_cap_t *)impl;
    return cap ? cap->fsm.restore_token : "";
}
