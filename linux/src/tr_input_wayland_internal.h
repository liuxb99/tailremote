#pragma once

#include "tr_input.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

enum {
    TR_XKB_MOD_SHIFT = 1u << 0,
    TR_XKB_MOD_LOCK  = 1u << 1,
    TR_XKB_MOD_CTRL  = 1u << 2,
    TR_XKB_MOD_MOD1  = 1u << 3, /* Alt */
    TR_XKB_MOD_MOD2  = 1u << 4, /* NumLock */
    TR_XKB_MOD_MOD4  = 1u << 6, /* Super / Meta */
};

/* Linux evdev keycodes for modifier tracking */
enum {
    TR_KEY_LEFTCTRL   = 29,
    TR_KEY_LEFTSHIFT  = 42,
    TR_KEY_RIGHTSHIFT = 54,
    TR_KEY_LEFTALT    = 56,
    TR_KEY_CAPSLOCK   = 58,
    TR_KEY_NUMLOCK    = 69,
    TR_KEY_RIGHTCTRL  = 97,
    TR_KEY_RIGHTALT   = 100,
    TR_KEY_LEFTMETA   = 125,
    TR_KEY_RIGHTMETA  = 126,
};

#define TR_INPUT_MAX_OUTPUTS 16

typedef struct tr_input_output {
    bool in_use;
    struct tr_input *owner;
    uint32_t global_name;
    uint32_t version;
    struct wl_output *output;
    char name[64];
} tr_input_output_t;

struct tr_input {
    pthread_mutex_t lock;

    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_seat *seat;
    struct wl_compositor *compositor;

    struct zwlr_virtual_pointer_manager_v1 *vptr_mgr;
    uint32_t vptr_mgr_version;
    struct zwlr_virtual_pointer_v1 *vptr;

    tr_input_output_t outputs[TR_INPUT_MAX_OUTPUTS];
    char target_output_name[64];
    bool bound_to_output;
    uint32_t bound_output_global;
    bool outputs_dirty;
    bool new_output_added;

    struct zwp_virtual_keyboard_manager_v1 *vkbd_mgr;
    struct zwp_virtual_keyboard_v1 *vkbd;

    struct zwp_idle_inhibit_manager_v1 *idle_mgr;
    struct wl_surface *idle_surface;
    struct zwp_idle_inhibitor_v1 *idle_inhibitor;

    uint32_t held_buttons;      /* bitmask by DOM button_index (0..4) */
    uint64_t pressed_keys[4];   /* bitset for Linux evdev keycodes 0..255 */
    uint32_t mods_depressed;
    uint32_t mods_locked;

    /* X11 prototype backend (R2): non-NULL when tr_backend_uses_x11() */
    void    *x11_impl;
    /* Portal RemoteDesktop backend (R3): non-NULL when tr_backend_uses_portal() */
    void    *portal_impl;
};

uint32_t tr_input_now_ms(void);
bool tr_input_key_bitset_get(const uint64_t bits[4], uint32_t keycode);
void tr_input_key_bitset_set(uint64_t bits[4], uint32_t keycode, bool down);
int tr_input_upload_xkb_keymap(struct zwp_virtual_keyboard_v1 *vkbd);
/* DOM KeyboardEvent.code -> Linux evdev keycode (0 = unknown); impl in tr_input_keyboard.c */
uint32_t tr_input_dom_to_evdev(const char *code);

#ifdef TAILREMOTE_HAS_X11
/* X11 input backend (tr_input_x11.c) */
bool tr_capture_x11_resolve_rect(void *dpy, const char *display_id, int *rx, int *ry, int *rw, int *rh);
void *tr_x11input_create(const char *display_id);
void tr_x11input_destroy(void *impl);
void tr_x11input_set_output(void *impl, const char *display_id);
void tr_x11input_mouse_move(void *impl, double norm_x, double norm_y);
void tr_x11input_mouse_button(void *impl, uint32_t button_index, bool down);
void tr_x11input_mouse_wheel(void *impl, double dx, double dy);
void tr_x11input_key(void *impl, const char *dom_code, bool down, uint8_t mods);
void tr_x11input_release_all(void *impl);
#endif

#ifdef TAILREMOTE_HAS_PORTAL
/* Portal RemoteDesktop backend (src/portal/tr_portal_input.c) */
void *tr_portal_input_create_impl(const char *screencast_session_handle);
void tr_portal_input_destroy_impl(void *impl);
void tr_portal_input_mouse_move(void *impl, double norm_x, double norm_y, uint32_t stream_node_id);
void tr_portal_input_mouse_button(void *impl, uint32_t button_index, bool down, uint32_t stream_node_id);
void tr_portal_input_mouse_wheel(void *impl, double dx, double dy, uint32_t stream_node_id);
void tr_portal_input_key(void *impl, uint32_t evdev_keycode, bool down);
void tr_portal_input_release_all(void *impl);
void tr_portal_input_set_node_id(void *impl, uint32_t node_id);
#endif
