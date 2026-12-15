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

/* R6 helpers. Format ids here are synthetic stand-ins mapped by rank_fn. */
static int test_rank(uint32_t fmt, void *ud) {
    (void)ud;
    switch (fmt) {
    case 1001: return 0; /* BGRx-like best */
    case 1002: return 1;
    case 1003: return 2;
    default: return 1000;
    }
}

static void test_r6_helpers(void) {
    /* resolve_node: arg wins, bound fallback, both-zero unusable (fail-closed) */
    CHECK(tr_portal_resolve_node(7, 42) == 7, "resolve: arg wins");
    CHECK(tr_portal_resolve_node(0, 42) == 42, "resolve: bound fallback");
    CHECK(tr_portal_resolve_node(0, 0) == 0, "resolve: both zero -> unusable");

    /* sanitize_sender_token */
    char tok[128];
    size_t n = tr_portal_sanitize_sender_token(":1.42", tok, sizeof(tok));
    CHECK(n == 4 && strcmp(tok, "1_42") == 0, "sanitize :1.42 -> 1_42");
    n = tr_portal_sanitize_sender_token(NULL, tok, sizeof(tok));
    CHECK(strcmp(tok, "unknown") == 0 && n == 7, "sanitize NULL -> unknown");
    n = tr_portal_sanitize_sender_token(":abcdef", tok, 4);
    CHECK(n == 3 && strcmp(tok, "abc") == 0, "sanitize truncates to cap");

    /* choose_offer: explicit LINEAR beats explicit tiled at same rank */
    tr_portal_offer_t offers[] = {
        { 1001, 0x0100000000000000LL, true },
        { 1001, 0, true },
        { 1002, 0, true },
    };
    size_t idx = 99;
    CHECK(tr_portal_choose_offer(offers, 3, test_rank, NULL, &idx) && idx == 1,
          "offer: LINEAR preferred at best rank");
    /* unspecified-modifier offers rejected when explicit exists */
    tr_portal_offer_t offers2[] = {
        { 1001, 0, false },
        { 1003, 5, true },
    };
    CHECK(tr_portal_choose_offer(offers2, 2, test_rank, NULL, &idx) && idx == 1,
          "offer: unspecified rejected when explicit exists");
    /* no explicit anywhere: unspecified still choosable (SHM-only path) */
    tr_portal_offer_t offers3[] = {
        { 1002, 0, false },
        { 1001, 0, false },
    };
    CHECK(tr_portal_choose_offer(offers3, 2, test_rank, NULL, &idx) && idx == 1,
          "offer: best rank when none explicit");
    /* unsupported format only -> no choice */
    tr_portal_offer_t offers4[] = { { 9999, 0, true } };
    CHECK(!tr_portal_choose_offer(offers4, 1, test_rank, NULL, &idx),
          "offer: unsupported format rejected");

    /* frame_stride guards */
    uint32_t stride = 0;
    CHECK(tr_portal_frame_stride(1920, 1080, 1920 * 4 * 1080, &stride) && stride == 7680,
          "stride: tight pack");
    CHECK(tr_portal_frame_stride(1920, 1080, 7936 * 1080, &stride) && stride == 7936,
          "stride: padded rows preserved");
    CHECK(!tr_portal_frame_stride(1920, 1080, 1000, &stride), "stride: undersized chunk rejected");
    CHECK(!tr_portal_frame_stride(0, 1080, 1000, &stride), "stride: zero width rejected");
}

/* R7 token flows: fake transport = driver feeding mock portal Responses. */
static void test_r7_token_flows(void) {
    /* Path A: with token (免彈窗流程) — token offered, new token stored */
    tr_portal_fsm_t f;
    tr_portal_fsm_init_with_token(&f, "tok-stored-A");
    CHECK(f.has_token_in && strcmp(f.token_in, "tok-stored-A") == 0, "A: token_in loaded");
    tr_portal_event_t_in e = ev(TR_PE_SESSION_CREATED);
    e.str_arg = "/session/a";
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_SELECT_SOURCES, "A: -> SELECT (transport offers token)");
    e = ev(TR_PE_SELECT_OK); e.response_code = 0;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_START, "A: select ok -> START");
    e = ev(TR_PE_START_OK); e.response_code = 0; e.node_id = 51; e.width = 1920; e.height = 1080;
    e.str_arg = "tok-fresh-A2";
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_OPEN_PW, "A: start ok -> OPEN_PW");
    CHECK(f.has_restore_token && strcmp(f.restore_token, "tok-fresh-A2") == 0, "A: fresh token captured for persist");
    CHECK(!f.token_fallback_used, "A: no fallback needed");

    /* Path B: no token (首次授權) — same sequence, no token held */
    tr_portal_fsm_init_with_token(&f, NULL);
    CHECK(!f.has_token_in, "B: no token_in");
    e = ev(TR_PE_SESSION_CREATED); e.str_arg = "/session/b";
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_SELECT_SOURCES, "B: -> SELECT (no token)");
    e = ev(TR_PE_SELECT_OK); e.response_code = 0;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_START, "B: select ok -> START (consent UI)");
    e = ev(TR_PE_START_OK); e.response_code = 0; e.node_id = 52; e.width = 1280; e.height = 720;
    e.str_arg = "tok-first-B";
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_OPEN_PW, "B: start ok -> OPEN_PW");
    CHECK(f.has_restore_token && strcmp(f.restore_token, "tok-first-B") == 0, "B: first token captured");

    /* Path C: token rejected -> fallback retry once without token, then succeed */
    tr_portal_fsm_init_with_token(&f, "tok-stale-C");
    e = ev(TR_PE_SESSION_CREATED); e.str_arg = "/session/c";
    tr_portal_fsm_handle(&f, &e);
    e = ev(TR_PE_RESPONSE_ERROR); e.response_code = 2;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_SELECT_SOURCES, "C: rejected -> retry SELECT");
    CHECK(f.state == TR_PF_SESSION_CREATED && f.token_fallback_used && !f.has_token_in,
          "C: fallback state, token cleared");
    e = ev(TR_PE_SELECT_OK); e.response_code = 0;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_START, "C: retry select ok -> START");
    e = ev(TR_PE_START_OK); e.response_code = 0; e.node_id = 53; e.width = 2560; e.height = 1440;
    e.str_arg = "tok-refreshed-C";
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_CALL_OPEN_PW, "C: fallback start ok");
    /* second error after fallback -> FAILED (no loop) */
    tr_portal_fsm_init_with_token(&f, "tok-stale-C2");
    e = ev(TR_PE_SESSION_CREATED); e.str_arg = "/session/c2";
    tr_portal_fsm_handle(&f, &e);
    e = ev(TR_PE_RESPONSE_ERROR); e.response_code = 2;
    tr_portal_fsm_handle(&f, &e); /* fallback consumed */
    e = ev(TR_PE_RESPONSE_ERROR); e.response_code = 2;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_ABORT && f.state == TR_PF_FAILED,
          "C: second rejection -> FAILED (no infinite retry)");
    /* cancel never falls back */
    tr_portal_fsm_init_with_token(&f, "tok-cancel-C3");
    e = ev(TR_PE_SESSION_CREATED); e.str_arg = "/session/c3";
    tr_portal_fsm_handle(&f, &e);
    e = ev(TR_PE_RESPONSE_CANCEL); e.response_code = 1;
    CHECK(tr_portal_fsm_handle(&f, &e) == TR_PA_ABORT && f.cancelled && !f.token_fallback_used,
          "C: user cancel -> FAILED, no fallback");

    /* RemoteDesktop token fallback mirrors screencast */
    tr_portal_rfsm_t rf;
    tr_portal_rfsm_init_with_token(&rf, "rd-tok-1");
    CHECK(rf.has_token_in, "RD: token_in loaded");
    e = ev(TR_PE_SESSION_CREATED); e.str_arg = "/session/rd";
    CHECK(tr_portal_rfsm_handle(&rf, &e) == TR_RA_CALL_SELECT_DEVICES, "RD: -> SELECT_DEVICES");
    e = ev(TR_PE_RESPONSE_ERROR); e.response_code = 2;
    CHECK(tr_portal_rfsm_handle(&rf, &e) == TR_RA_CALL_SELECT_DEVICES, "RD: rejected -> retry");
    CHECK(rf.token_fallback_used && !rf.has_token_in, "RD: fallback consumed, token cleared");
    e = ev(TR_PE_SELECT_OK); e.response_code = 0;
    CHECK(tr_portal_rfsm_handle(&rf, &e) == TR_RA_CALL_START, "RD: retry select ok -> START");
    e = ev(TR_PE_START_OK); e.response_code = 0;
    CHECK(tr_portal_rfsm_handle(&rf, &e) == TR_RA_DONE, "RD: fallback start ok -> DONE");
}

int main(void) {
    test_screencast_happy();
    test_screencast_cancel();
    test_screencast_errors();
    test_remotedesktop();
    test_r6_helpers();
    test_r7_token_flows();
    if (g_fail) { printf("FAIL test_portal_fsm (%d failures)\n", g_fail); return 1; }
    printf("PASS test_portal_fsm (mock portal responses, screencast+remotedesktop FSM)\n");
    return 0;
}
