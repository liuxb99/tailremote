#pragma once
/*
 * Portal ScreenCast/RemoteDesktop session state machines — PURE logic layer.
 * No D-Bus/GIO/PipeWire dependencies: transport (tr_portal.c) feeds events
 * parsed from portal Response signals / PipeWire callbacks, FSM returns the
 * next transport action. Unit-testable with mock D-Bus responses
 * (tests/test_portal_fsm.c). Runtime on real GNOME/KDE: BLOCKED (R3).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- ScreenCast capture FSM ---------- */
typedef enum {
    TR_PF_IDLE = 0,
    TR_PF_SESSION_CREATED,     /* CreateSession done */
    TR_PF_SOURCES_SELECTED,    /* SelectSources done (consent granted) */
    TR_PF_STARTED,             /* Start done, streams[] known */
    TR_PF_PW_CONNECTED,        /* OpenPipeWireRemote + pw_stream_connect done */
    TR_PF_STREAMING,           /* first frame seen */
    TR_PF_FAILED,
} tr_portal_fsm_state_t;

typedef enum {
    TR_PE_SESSION_CREATED,     /* CreateSession response ok (str_arg=session_handle) */
    TR_PE_SELECT_OK,           /* SelectSources response code 0 */
    TR_PE_START_OK,            /* Start response code 0 (node/size/token in event) */
    TR_PE_PW_CONNECTED,        /* OpenPipeWireRemote ok + stream connected */
    TR_PE_PW_FIRST_FRAME,
    TR_PE_RESPONSE_CANCEL,     /* portal Response code 1 (user cancelled) */
    TR_PE_RESPONSE_ERROR,      /* portal Response code 2 / other */
    TR_PE_DBUS_ERROR,          /* transport-level D-Bus error */
    TR_PE_PW_ERROR,            /* PipeWire error/disconnect */
    TR_PE_STOP,                /* local stop request */
} tr_portal_event_t;

typedef enum {
    TR_PA_NONE = 0,
    TR_PA_CALL_SELECT_SOURCES,
    TR_PA_CALL_START,
    TR_PA_CALL_OPEN_PW,
    TR_PA_CONNECT_PW_STREAM,
    TR_PA_DONE,                /* streaming achieved */
    TR_PA_ABORT,               /* tear down (close session if any) */
} tr_portal_action_t;

typedef struct {
    tr_portal_event_t type;
    uint32_t response_code;    /* portal Response code for *_OK/_CANCEL/_ERROR */
    uint32_t node_id;          /* START_OK: PipeWire stream node id */
    int width, height;         /* START_OK: stream size */
    const char *str_arg;       /* SESSION_CREATED: session_handle; START_OK: restore_token or NULL */
} tr_portal_event_t_in;

typedef struct {
    tr_portal_fsm_state_t state;
    char session_handle[256];
    uint32_t node_id;
    int width, height;
    char restore_token[256];
    bool has_restore_token;
    bool cancelled;            /* failure was user cancellation */
    /* R7 restore-token reuse: token_in offered on (re)SelectSources;
     * RESPONSE_ERROR with token -> one fallback retry without token. */
    char token_in[256];
    bool has_token_in;
    bool token_fallback_used;
} tr_portal_fsm_t;

void tr_portal_fsm_init(tr_portal_fsm_t *fsm);
void tr_portal_fsm_init_with_token(tr_portal_fsm_t *fsm, const char *restore_token_or_null);
tr_portal_action_t tr_portal_fsm_handle(tr_portal_fsm_t *fsm, const tr_portal_event_t_in *ev);

/* ---------- RemoteDesktop input FSM ---------- */
typedef enum {
    TR_RF_IDLE = 0,
    TR_RF_SESSION_CREATED,
    TR_RF_DEVICES_SELECTED,
    TR_RF_STARTED,
    TR_RF_FAILED,
} tr_portal_rfsm_state_t;

typedef struct {
    tr_portal_rfsm_state_t state;
    char session_handle[256];
    bool cancelled;
    char token_in[256];
    bool has_token_in;
    bool token_fallback_used;
} tr_portal_rfsm_t;

void tr_portal_rfsm_init(tr_portal_rfsm_t *fsm);
void tr_portal_rfsm_init_with_token(tr_portal_rfsm_t *fsm, const char *restore_token_or_null);
/* events reuse tr_portal_event_t: SESSION_CREATED -> CALL select-devices (ABI via action below) */
typedef enum {
    TR_RA_NONE = 0,
    TR_RA_CALL_SELECT_DEVICES,
    TR_RA_CALL_START,
    TR_RA_DONE,
    TR_RA_ABORT,
} tr_portal_raction_t;
tr_portal_raction_t tr_portal_rfsm_handle(tr_portal_rfsm_t *fsm, const tr_portal_event_t_in *ev);

/* ---------- R6: pure helpers (unit-tested, no transport deps) ---------- */

/* Resolve effective screencast node_id for a RemoteDesktop Notify call:
 * explicit per-call arg wins, else bound node; 0 = unusable (fail-closed). */
uint32_t tr_portal_resolve_node(uint32_t arg_node, uint32_t bound_node);

/* Sanitize a D-Bus unique name (":1.42") into a portal sender token ("1_42")
 * for building Request object paths. Returns length written (excluding NUL). */
size_t tr_portal_sanitize_sender_token(const char *unique_name, char *out, size_t cap);

/* One EnumFormat offer candidate parsed from a SPA Format pod. */
typedef struct {
    uint32_t format_id;    /* spa_video_format enum value */
    int64_t modifier;      /* DRM modifier; valid only when has_modifier */
    bool has_modifier;     /* false = pod carried no modifier prop/choice */
} tr_portal_offer_t;

/* Choose an offer: prefer format rank (BGRx>BGRA>RGBx>RGBA by caller rank fn
 * order via format_rank_cb), then explicit LINEAR modifier (0), then any
 * explicit modifier. Offers WITHOUT any modifier prop are rejected when at
 * least one explicit-modifier offer exists; caller-provided rank callback
 * maps format_id -> rank (lower better, >=100 = unsupported).
 * Returns true and sets *chosen_idx when a usable offer exists. */
typedef int (*tr_portal_format_rank_fn)(uint32_t format_id, void *ud);
bool tr_portal_choose_offer(const tr_portal_offer_t *offers, size_t n,
                            tr_portal_format_rank_fn rank_fn, void *rank_ud,
                            size_t *chosen_idx);

/* Per-plane stride for negotiated 4bpp single-plane frames:
 * stride = chunk_size/height when divisible and >= width*4, else width*4;
 * fails (false) when chunk_size < stride_min*height or args invalid. */
bool tr_portal_frame_stride(uint32_t width, uint32_t height, uint32_t chunk_size,
                            uint32_t *stride_out);

#ifdef __cplusplus
}
#endif
