/*
 * Portal FSM unit test with mock D-Bus responses (R3).
 * Pure layer: no session bus / compositor needed. Runtime on real
 * GNOME/KDE remains BLOCKED; this test only proves the state machine
 * sequencing mirrors REPORT-R2 §4.1/§4.3 call order.
 * Exit non-zero on any failed expectation.
 */
#include "portal/tr_portal_fsm.h"
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); g_fail++; } \
    else { printf("ok: %s\n", msg); } \
} while (0)

static tr_portal_event_t_in ev(tr_portal_event_t t) {
    tr_portal_event_t_in e;
    memset(&e, 0, sizeof(e));
    e.type = t;
    return e;
}

static void test_screencast_happy(void) {
    tr_portal_fsm_t f;
    tr_portal_fsm_init(&f);
    CHECK(f.state == TR_PF_IDLE, "init IDLE");

    tr_portal_event_t_in e = ev(TR_PE_SESSION_CREATED);
    e.str_arg = "/org/freedesktop/portal/desktop/session/abc/xyz";
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_SELECT_SOURCES, "session -> SELECT_SOURCES");
    CHECK(f.state == TR_PF_SESSION_CREATED, "state SESSION_CREATED");
    CHECK(strstr(f.session_handle, "xyz") != NULL, "handle stored");

    e = ev(TR_PE_SELECT_OK); e.response_code = 0;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_START, "select ok -> START");
    CHECK(f.state == TR_PF_SOURCES_SELECTED, "state SOURCES_SELECTED");

    e = ev(TR_PE_START_OK); e.response_code = 0; e.node_id = 42; e.width = 1920; e.height = 1080;
    e.str_arg = "restore-token-1";
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_OPEN_PW, "start ok -> OPEN_PW");
    CHECK(f.state == TR_PF_STARTED && f.node_id == 42 && f.width == 1920, "streams stored");
    CHECK(f.has_restore_token && strcmp(f.restore_token, "restore-token-1") == 0, "restore token stored");

    e = ev(TR_PE_PW_CONNECTED);
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CONNECT_PW_STREAM, "pw -> CONNECT_PW_STREAM");
    CHECK(f.state == TR_PF_PW_CONNECTED, "state PW_CONNECTED");

    e = ev(TR_PE_PW_FIRST_FRAME);
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_DONE, "first frame -> DONE");
    CHECK(f.state == TR_PF_STREAMING, "state STREAMING");

    e = ev(TR_PE_STOP);
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_ABORT, "stop -> ABORT");
    CHECK(f.state == TR_PF_IDLE, "stop -> IDLE");
}

static void test_screencast_cancel(void) {
    tr_portal_fsm_t f;
    tr_portal_fsm_init(&f);
    tr_portal_event_t_in e = ev(TR_PE_SESSION_CREATED);
    e.str_arg = "/session/x";
    tr_portal_fsm_handle(&f, &e);
    e = ev(TR_PE_RESPONSE_CANCEL); e.response_code = 1;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_ABORT, "user cancel at select -> ABORT");
    CHECK(f.state == TR_PF_FAILED && f.cancelled, "cancelled flag set");
}

static void test_screencast_errors(void) {
    tr_portal_fsm_t f;
    tr_portal_fsm_init(&f);
    tr_portal_event_t_in e = ev(TR_PE_SESSION_CREATED);
    e.str_arg = "/session/x";
    tr_portal_fsm_handle(&f, &e);
    /* out-of-order: START_OK before SELECT_OK must fail */
    e = ev(TR_PE_START_OK); e.response_code = 0; e.node_id = 7; e.width = 800; e.height = 600;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_ABORT, "out-of-order START_OK -> ABORT");
    CHECK(f.state == TR_PF_FAILED && !f.cancelled, "out-of-order FAILED");

    tr_portal_fsm_init(&f);
    e = ev(TR_PE_SESSION_CREATED); e.str_arg = "/session/y";
    tr_portal_fsm_handle(&f, &e);
    e = ev(TR_PE_SELECT_OK); e.response_code = 0;
    tr_portal_fsm_handle(&f, &e);
    e = ev(TR_PE_START_OK); e.response_code = 0; e.node_id = 0; e.width = 0; e.height = 0;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_ABORT, "empty streams -> ABORT");
    CHECK(f.state == TR_PF_FAILED, "empty streams FAILED");

    tr_portal_fsm_init(&f);
    e = ev(TR_PE_SESSION_CREATED); e.str_arg = "/session/z";
    tr_portal_fsm_handle(&f, &e);
    e = ev(TR_PE_SELECT_OK); e.response_code = 0;
    tr_portal_fsm_handle(&f, &e);
    e = ev(TR_PE_START_OK); e.response_code = 0; e.node_id = 9; e.width = 1280; e.height = 720;
    tr_portal_fsm_handle(&f, &e);
    e = ev(TR_PE_PW_ERROR);
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_ABORT, "pw error -> ABORT");
    CHECK(f.state == TR_PF_FAILED, "pw error FAILED");
}

static void test_remotedesktop(void) {
    tr_portal_rfsm_t f;
    tr_portal_rfsm_init(&f);
    tr_portal_event_t_in e = ev(TR_PE_SESSION_CREATED);
    e.str_arg = "/session/rd1";
    CHECK(tr_portal_rfsm_handle(&f, &e) == TR_RA_CALL_SELECT_DEVICES, "rd session -> SELECT_DEVICES");
    e = ev(TR_PE_SELECT_OK); e.response_code = 0;
    CHECK(tr_portal_rfsm_handle(&f, &e) == TR_RA_CALL_START, "rd select ok -> START");
    e = ev(TR_PE_START_OK); e.response_code = 0;
    CHECK(tr_portal_rfsm_handle(&f, &e) == TR_RA_DONE, "rd start ok -> DONE");
    CHECK(f.state == TR_RF_STARTED, "rd STARTED");

    tr_portal_rfsm_init(&f);
    e = ev(TR_PE_START_OK); e.response_code = 0;
    CHECK(tr_portal_rfsm_handle(&f, &e) == TR_RA_ABORT, "rd out-of-order -> ABORT");
    CHECK(f.state == TR_RF_FAILED, "rd FAILED");
}

int main(void) {
    test_screencast_happy();
    test_screencast_cancel();
    test_screencast_errors();
    test_remotedesktop();
    if (g_fail) { printf("FAIL test_portal_fsm (%d failures)\n", g_fail); return 1; }
    printf("PASS test_portal_fsm (mock portal responses, screencast+remotedesktop FSM)\n");
    return 0;
}
