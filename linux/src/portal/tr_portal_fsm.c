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
    if (!fsm) return;
    memset(fsm, 0, sizeof(*fsm));
    fsm->state = TR_PF_IDLE;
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
        return fail(fsm, true);
    case TR_PE_RESPONSE_ERROR:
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
    if (!fsm) return;
    memset(fsm, 0, sizeof(*fsm));
    fsm->state = TR_RF_IDLE;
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
