cmake_minimum_required(VERSION 3.20)
project(TailRemoteLinux LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

# Reuse shared pure-C11 TailRTC with system OpenSSL 3
set(TAILRTC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(TAILRTC_CRYPTO_BACKEND "openssl" CACHE STRING "" FORCE)
set(TAILRTC_DTLS_SERVER_ONLY ON CACHE BOOL "" FORCE)
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../tailrtc" "${CMAKE_CURRENT_BINARY_DIR}/tailrtc")

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(WAYLAND_PROTOCOLS REQUIRED wayland-protocols)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
pkg_check_modules(PIPEWIRE QUIET IMPORTED_TARGET libpipewire-0.3)

# X11 backend (R2 prototype): option ON = auto-detect; missing libs -> disabled w/ warning.
# Debian: libx11-dev libxdamage-dev libxext-dev libxtst-dev libxrandr-dev
option(TAILREMOTE_X11 "Build X11 capture/input backend (auto-detect, default ON)" ON)
set(TR_HAS_X11 OFF)
if(TAILREMOTE_X11)
  pkg_check_modules(X11LIB QUIET IMPORTED_TARGET x11)
  pkg_check_modules(XDAMAGELIB QUIET IMPORTED_TARGET xdamage)
  pkg_check_modules(XEXTLIB QUIET IMPORTED_TARGET xext)
  pkg_check_modules(XTESTLIB QUIET IMPORTED_TARGET xtst)
  pkg_check_modules(XRANDRLIB QUIET IMPORTED_TARGET xrandr)
  if(X11LIB_FOUND AND XDAMAGELIB_FOUND AND XEXTLIB_FOUND AND XTESTLIB_FOUND AND XRANDRLIB_FOUND)
    set(TR_HAS_X11 ON)
    message(STATUS "TailRemote: X11 backend enabled (x11/xdamage/xext/xtst/xrandr found)")
  else()
    message(WARNING "TailRemote: X11 backend requested but libs missing; disabled. Install: libx11-dev libxdamage-dev libxext-dev libxtst-dev libxrandr-dev")
  endif()
endif()

set(TR_WL_GENERATED_HDRS "")
set(TR_WL_GENERATED_SRCS "")

# Portal backend (R3): GIO + PipeWire both required; else disabled w/ warning.
# Debian build deps: libglib2.0-dev (+ libpipewire-0.3-dev above).
option(TAILREMOTE_PORTAL "Build xdg-desktop-portal ScreenCast/RemoteDesktop backend (auto-detect, default ON)" ON)
set(TR_HAS_PORTAL OFF)
if(TAILREMOTE_PORTAL)
  pkg_check_modules(GIOLIB QUIET IMPORTED_TARGET gio-2.0)
  if(GIOLIB_FOUND AND PIPEWIRE_FOUND)
    set(TR_HAS_PORTAL ON)
    message(STATUS "TailRemote: Portal backend enabled (gio-2.0 + libpipewire found)")
  else()
    message(WARNING "TailRemote: Portal backend requested but gio-2.0/libpipewire missing; disabled. Install: libglib2.0-dev libpipewire-0.3-dev")
  endif()
endif()

function(tr_add_wayland_protocol XML_PATH NAME)
  set(_hdr "${CMAKE_CURRENT_BINARY_DIR}/${NAME}-client-protocol.h")
  set(_src "${CMAKE_CURRENT_BINARY_DIR}/${NAME}-protocol.c")
  add_custom_command(
    OUTPUT "${_hdr}"
    COMMAND ${WAYLAND_SCANNER} client-header "${XML_PATH}" "${_hdr}"
    DEPENDS "${XML_PATH}"
    COMMENT "Generating ${NAME}-client-protocol.h"
  )
  add_custom_command(
    OUTPUT "${_src}"
    COMMAND ${WAYLAND_SCANNER} private-code "${XML_PATH}" "${_src}"
    DEPENDS "${XML_PATH}"
    COMMENT "Generating ${NAME}-protocol.c"
  )
  list(APPEND TR_WL_GENERATED_HDRS "${_hdr}")
  list(APPEND TR_WL_GENERATED_SRCS "${_src}")
  set(TR_WL_GENERATED_HDRS "${TR_WL_GENERATED_HDRS}" PARENT_SCOPE)
  set(TR_WL_GENERATED_SRCS "${TR_WL_GENERATED_SRCS}" PARENT_SCOPE)
endfunction()

tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-screencopy-unstable-v1.xml" "wlr-screencopy-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/unstable/linux-dmabuf/linux-dmabuf-unstable-v1.xml" "linux-dmabuf-unstable-v1")
tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-virtual-pointer-unstable-v1.xml" "wlr-virtual-pointer-unstable-v1")
tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml" "wlr-layer-shell-unstable-v1")
tr_add_wayland_protocol("${CMAKE_CURRENT_SOURCE_DIR}/protocols/virtual-keyboard-unstable-v1.xml" "virtual-keyboard-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/unstable/idle-inhibit/idle-inhibit-unstable-v1.xml" "idle-inhibit-unstable-v1")
tr_add_wayland_protocol("${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml" "xdg-shell")

set(TR_SHARED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../shared")

add_library(tailopus STATIC
  "${TR_SHARED_DIR}/TailOpus.c"
)
target_include_directories(tailopus PUBLIC
  "${TR_SHARED_DIR}"
)
target_compile_options(tailopus PRIVATE
  $<$<CONFIG:Release>:-Os>
  $<$<NOT:$<CONFIG:Release>>:-O2>
  -ffunction-sections -fdata-sections
  $<$<CONFIG:Release>:-fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)

add_library(tailhttp STATIC
  src/tailhttp/tailhttp.c
  src/tailhttp/tailhttp_request.c
  src/tailhttp/tailhttp_response.c
)
target_include_directories(tailhttp
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src"
  PRIVATE "${TR_SHARED_DIR}"
)
target_compile_definitions(tailhttp PRIVATE _GNU_SOURCE)
target_compile_options(tailhttp PRIVATE
  -Wall -Wextra -Werror
  $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  $<$<CONFIG:Release>:-Os -ffunction-sections -fdata-sections -fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_options(tailhttp INTERFACE
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_libraries(tailhttp PRIVATE pthread)

set(TR_WOL_SOURCES
  src/wol/tr_wol.c
  src/wol/tr_wol_cache.c
  src/wol/tr_wol_relay.c
)

set(TR_LINUX_SOURCES
  src/tr_backend_select.c
  src/portal/tr_portal_fsm.c
  src/portal/tr_portal_token_store.c
  src/tr_json.c
  src/tr_proc.c
  src/tr_settings.c
  src/tr_tailscale.c
  src/transfer/tr_transfer.c
  src/transfer/tr_transfer_clipboard.c
  ${TR_WOL_SOURCES}
  src/host/tr_host.c
  src/host/tr_host_http.c
  src/host/tr_host_status.c
  src/host/tr_host_media.c
  src/host/tr_host_offer.c
  src/host/tr_host_sessions.c
  src/host/tr_host_transfer.c
  src/capture/tr_capture_hypr.c
  src/capture/tr_capture_displays.c
  src/capture/tr_capture_wayland.c
  src/encoder/tr_encoder_nvenc.c
  src/encoder/tr_encoder_nvenc_probe.c
  src/encoder/tr_encoder_vaapi.c
  src/encoder/tr_vaapi_device.c
  src/encoder/tr_vaapi_upload.c
  src/encoder/tr_vaapi_bitstream.c
  src/encoder/tr_vaapi_buffers.c
  src/encoder/tr_encoder.c
  src/tr_input_wayland.c
  src/tr_input_keyboard.c
  src/tr_clipboard_wayland.c
  src/tr_wayland_dnd.c
  src/tr_wayland_dnd_protocol.c
  src/tr_drop_target_hypr.c
  src/tr_drop_target_geometry.c
  src/tr_audio_pipewire.c
  src/tr_omarchy.c
  src/panel/tr_panel_state.c
  src/panel/tr_panel_peers.c
  src/panel/tr_panel_runtime.c
  src/panel/tr_panel_layout.c
  src/panel/tr_panel_draw.c
  src/panel/tr_panel_render.c
  src/panel/tr_panel_actions.c
  src/panel/tr_panel_peer_actions.c
  src/panel/tr_panel_events.c
  src/panel/tr_panel_wayland.c
  "${TR_SHARED_DIR}/MiniQr.c"
  ${TR_WL_GENERATED_SRCS}
  ${TR_WL_GENERATED_HDRS}
)

if(TR_HAS_X11)
  list(APPEND TR_LINUX_SOURCES
    src/capture/tr_capture_x11.c
    src/tr_input_x11.c
  )
endif()
if(TR_HAS_PORTAL)
  list(APPEND TR_LINUX_SOURCES
    src/portal/tr_portal.c
    src/portal/tr_portal_input.c
  )
endif()

add_executable(tailremote ${TR_LINUX_SOURCES} src/main.c)
target_include_directories(tailremote PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${TR_SHARED_DIR}"
  "${CMAKE_CURRENT_BINARY_DIR}"
)
if(NOT DEFINED TAILREMOTE_VERSION)
  set(TAILREMOTE_VERSION "2.0.0")
endif()
target_compile_definitions(tailremote PRIVATE
  TAILREMOTE_VERSION="${TAILREMOTE_VERSION}"
  TAILREMOTE_HAS_VAAPI=1
  _GNU_SOURCE
)
target_compile_options(tailremote PRIVATE
  -Wall -Wextra -Werror
  $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  $<$<CONFIG:Release>:-Os -ffunction-sections -fdata-sections -fvisibility=hidden -fno-exceptions -fno-unwind-tables -fno-asynchronous-unwind-tables -fomit-frame-pointer -fno-ident -fmerge-all-constants>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
set_source_files_properties(${TR_WL_GENERATED_SRCS} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter")

target_link_options(tailremote PRIVATE
  $<$<CONFIG:Release>:-Wl,--gc-sections -Wl,--as-needed -Wl,--build-id=none>
  $<$<AND:$<CONFIG:Release>,$<C_COMPILER_ID:GNU>>:-flto=auto>
)
target_link_libraries(tailremote PRIVATE
  tailrtc
  tailopus
  tailhttp
  PkgConfig::WAYLAND_CLIENT
  dl
  pthread
  m
)
if(PIPEWIRE_FOUND)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_PIPEWIRE=1)
  target_link_libraries(tailremote PRIVATE PkgConfig::PIPEWIRE)
endif()
if(TR_HAS_PORTAL)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_PORTAL=1)
  target_link_libraries(tailremote PRIVATE PkgConfig::GIOLIB)
  if(PIPEWIRE_FOUND)
    target_link_libraries(tailremote PRIVATE PkgConfig::PIPEWIRE)
  endif()
endif()
if(TR_HAS_X11)
  target_compile_definitions(tailremote PRIVATE TAILREMOTE_HAS_X11=1)
  target_link_libraries(tailremote PRIVATE PkgConfig::X11LIB PkgConfig::XDAMAGELIB PkgConfig::XEXTLIB PkgConfig::XTESTLIB PkgConfig::XRANDRLIB)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(test_transfer_pacer tests/test_transfer_pacer.c)
  add_test(NAME test_transfer_pacer COMMAND test_transfer_pacer)

  add_executable(test_capture_fit tests/test_capture_fit.c)
  target_compile_definitions(test_capture_fit PRIVATE _GNU_SOURCE)
  target_compile_options(test_capture_fit PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_capture_fit COMMAND test_capture_fit)

  add_executable(test_input_keymap tests/test_input_keymap.c)
  target_include_directories(test_input_keymap PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
  )
  target_compile_options(test_input_keymap PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_input_keymap COMMAND test_input_keymap)

  add_executable(test_proc
    tests/test_proc.c
    src/tr_proc.c
  )
  target_include_directories(test_proc PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
  )
  target_compile_definitions(test_proc PRIVATE _GNU_SOURCE)
  target_compile_options(test_proc PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_proc COMMAND test_proc)

  add_executable(test_wol
    tests/test_wol.c
    ${TR_WOL_SOURCES}
    src/tr_settings.c
    src/tr_json.c
  )
  target_include_directories(test_wol PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_wol PRIVATE _GNU_SOURCE)
  target_compile_options(test_wol PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_wol PRIVATE dl)
  add_test(NAME test_wol COMMAND test_wol)

  add_executable(tailhttp_test_host
    tests/tailhttp_test_host.c
    src/tr_json.c
  )
  target_include_directories(tailhttp_test_host PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(tailhttp_test_host PRIVATE _GNU_SOURCE)
  target_compile_options(tailhttp_test_host PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(tailhttp_test_host PRIVATE
    tailhttp
    pthread
  )

  add_executable(test_tailhttp_guards
    tests/test_tailhttp_guards.c
    src/tr_json.c
  )
  target_include_directories(test_tailhttp_guards PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${TR_SHARED_DIR}"
  )
  target_compile_definitions(test_tailhttp_guards PRIVATE _GNU_SOURCE)
  target_compile_options(test_tailhttp_guards PRIVATE
    -Wall -Wextra -Werror
    $<$<C_COMPILER_ID:GNU>:-Wno-format-truncation>
  )
  target_link_libraries(test_tailhttp_guards PRIVATE
    tailhttp
    pthread
  )
  add_test(NAME test_tailhttp_guards COMMAND test_tailhttp_guards)

  if(TR_HAS_X11)
    add_executable(test_x11_capture
      tests/test_x11_capture.c
      ${TR_LINUX_SOURCES}
    )
    target_include_directories(test_x11_capture PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/include"
      "${CMAKE_CURRENT_SOURCE_DIR}/src"
      "${TR_SHARED_DIR}"
      "${CMAKE_CURRENT_BINARY_DIR}"
    )
    target_compile_definitions(test_x11_capture PRIVATE
      TAILREMOTE_VERSION="${TAILREMOTE_VERSION}"
      TAILREMOTE_HAS_VAAPI=1
      TAILREMOTE_HAS_X11=1
      _GNU_SOURCE
    )
    if(PIPEWIRE_FOUND)
      target_compile_definitions(test_x11_capture PRIVATE TAILREMOTE_HAS_PIPEWIRE=1)
      target_link_libraries(test_x11_capture PRIVATE PkgConfig::PIPEWIRE)
    endif()
    target_compile_options(test_x11_capture PRIVATE -Wall -Wextra)
    target_link_libraries(test_x11_capture PRIVATE
      tailrtc tailopus tailhttp PkgConfig::WAYLAND_CLIENT
      PkgConfig::X11LIB PkgConfig::XDAMAGELIB PkgConfig::XEXTLIB PkgConfig::XTESTLIB PkgConfig::XRANDRLIB
      dl pthread m
    )
    if(TR_HAS_PORTAL)
      target_compile_definitions(test_x11_capture PRIVATE TAILREMOTE_HAS_PORTAL=1)
      target_link_libraries(test_x11_capture PRIVATE PkgConfig::GIOLIB)
    endif()
    add_test(NAME test_x11_capture COMMAND test_x11_capture)
    set_tests_properties(test_x11_capture PROPERTIES SKIP_RETURN_CODE 77)
    # Xvfb-wrapped variant: self-skips (77) when Xvfb unavailable
    add_test(NAME test_x11_capture_xvfb
      COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_xvfb_test.sh" $<TARGET_FILE:test_x11_capture>)
    set_tests_properties(test_x11_capture_xvfb PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
  endif()

  add_executable(test_portal_fsm
    tests/test_portal_fsm.c
    src/portal/tr_portal_fsm.c
  )
  target_include_directories(test_portal_fsm PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_compile_options(test_portal_fsm PRIVATE -Wall -Wextra -Werror)
  add_test(NAME test_portal_fsm COMMAND test_portal_fsm)

  add_executable(test_portal_token_store
    tests/test_portal_token_store.c
    src/portal/tr_portal_token_store.c
    src/tr_settings.c
    src/tr_json.c
  )
  target_include_directories(test_portal_token_store PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
  )
  target_compile_definitions(test_portal_token_store PRIVATE _GNU_SOURCE)
  target_compile_options(test_portal_token_store PRIVATE -Wall -Wextra -Werror -Wno-format-truncation)
  target_link_libraries(test_portal_token_store PRIVATE dl pthread m)
  add_test(NAME test_portal_token_store COMMAND test_portal_token_store)

  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(
      NAME test_tailhttp_contract
      COMMAND ${Python3_EXECUTABLE}
        "${CMAKE_CURRENT_SOURCE_DIR}/../tests/linux/test_tailhttp_contract.py"
        --host $<TARGET_FILE:tailhttp_test_host>
    )
  endif()
endif()
