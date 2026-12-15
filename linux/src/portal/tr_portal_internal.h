#pragma once
/* Portal transport internals (R3). GIO/PipeWire only in .c files. */
#include "tr_capture.h"
#include "tr_portal_fsm.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* --- capture (tr_portal.c) --- */
void *tr_portal_capture_create_impl(const char *display_hint, int target_fps,
                                    tr_frame_cb on_frame, tr_cursor_cb on_cursor,
                                    void *userdata, const char *restore_token /* may be NULL */);
int tr_portal_capture_start_impl(void *impl);
void tr_portal_capture_stop_impl(void *impl);
void tr_portal_capture_destroy_impl(void *impl);
void tr_portal_capture_request_settle_impl(void *impl);
uint32_t tr_portal_capture_node_id(const void *impl);
const char *tr_portal_capture_restore_token(const void *impl);

/* --- input (tr_portal_input.c) --- */
void *tr_portal_input_create_impl(const char *screencast_session_handle /* may be NULL */);
void tr_portal_input_destroy_impl(void *impl);
void tr_portal_input_mouse_move(void *impl, double norm_x, double norm_y, uint32_t stream_node_id);
void tr_portal_input_mouse_button(void *impl, uint32_t button_index, bool down, uint32_t stream_node_id);
void tr_portal_input_mouse_wheel(void *impl, double dx, double dy, uint32_t stream_node_id);
void tr_portal_input_key(void *impl, uint32_t evdev_keycode, bool down);
void tr_portal_input_release_all(void *impl);
