
# Droidspaces - Wayland compositor CMake build
#
# Builds libwayland-compositor.so from trierarch-packages compositor
# sources plus the Droidspaces JNI bridge.
#
# Source layout:
#   third_party/trierarch/
#     src/
#     protocol/generated/
#     build/wayland-install/include/
#
# Prebuilt dependencies:
#   ../jniLibs/${ANDROID_ABI}/libwayland-server.so
#   ../jniLibs/${ANDROID_ABI}/libffi.so
#
# Copyright (C) 2026 ravindu644
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22.1)
project(droidspaces-wayland C)

# ---------------------------------------------------------------------------
# Paths
# ---------------------------------------------------------------------------

set(TRIERARCH_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../third_party/trierarch"
)

set(PROTOCOL_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../third_party/wayland-scanner/src/protocol"
)

set(WAYLAND_INCLUDE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../third_party/wayland-scanner/src/include"
)

set(DMABUF_REPORT_INCLUDE
    "${TRIERARCH_ROOT}/dmabuf-device-report/include"
)

set(COMPOSITOR_SRC
    "${TRIERARCH_ROOT}/wayland-host/src"
)

set(JNILIBS_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}"
)

# ---------------------------------------------------------------------------
# Prebuilt shared libraries
# ---------------------------------------------------------------------------

add_library(wayland-server SHARED IMPORTED)

set_target_properties(wayland-server PROPERTIES
    IMPORTED_LOCATION
        "${JNILIBS_DIR}/libwayland-server.so"
)

add_library(ffi SHARED IMPORTED)

set_target_properties(ffi PROPERTIES
    IMPORTED_LOCATION
        "${JNILIBS_DIR}/libffi.so"
)

add_library(trierarch-wayland-host SHARED IMPORTED)

set_target_properties(trierarch-wayland-host PROPERTIES
    IMPORTED_LOCATION
        "${JNILIBS_DIR}/trierarch-wayland-host.so"
)

# ---------------------------------------------------------------------------
# Compositor library
# ---------------------------------------------------------------------------

add_library(wayland-compositor SHARED

    # Droidspaces JNI bridge
    #ds_wayland_bridge.c
    jni_bridge.c

    # Trierarch compositor core
    ${COMPOSITOR_SRC}/compositor.c
    ${COMPOSITOR_SRC}/dmabuf_feedback_device.c
    ${COMPOSITOR_SRC}/dmabuf_feedback_path.c
    ${COMPOSITOR_SRC}/output.c
    ${COMPOSITOR_SRC}/seat.c
    ${COMPOSITOR_SRC}/keycode_map.c
    ${COMPOSITOR_SRC}/pointer_constraints.c
    ${COMPOSITOR_SRC}/presentation.c
    ${COMPOSITOR_SRC}/buffer_shm.c
    ${COMPOSITOR_SRC}/linux_dmabuf.c
    ${COMPOSITOR_SRC}/egl_buffer.c
    ${COMPOSITOR_SRC}/renderer.c
    ${COMPOSITOR_SRC}/single_pixel_buffer.c
    ${COMPOSITOR_SRC}/viewporter.c
    ${COMPOSITOR_SRC}/surface.c
    ${COMPOSITOR_SRC}/subcompositor.c
    ${COMPOSITOR_SRC}/xdg_shell.c
    ${COMPOSITOR_SRC}/xdg_output.c
    ${COMPOSITOR_SRC}/xdg_decoration.c
    ${COMPOSITOR_SRC}/layer_shell.c
    ${COMPOSITOR_SRC}/explicit_sync.c

    # Scanout and Vulkan integration
    ${COMPOSITOR_SRC}/tvg_scanout.c
    ${COMPOSITOR_SRC}/vulkan_presenter.c

    # Generated protocol implementations
    ${PROTOCOL_DIR}/xdg-shell-protocol.c
    ${PROTOCOL_DIR}/linux-dmabuf-v1-protocol.c
    ${PROTOCOL_DIR}/single-pixel-buffer-v1-protocol.c
    ${PROTOCOL_DIR}/viewporter-protocol.c
    ${PROTOCOL_DIR}/pointer-constraints-protocol.c
    ${PROTOCOL_DIR}/presentation-time-protocol.c
    ${PROTOCOL_DIR}/xdg-output-unstable-v1-protocol.c
    ${PROTOCOL_DIR}/xdg-decoration-unstable-v1-protocol.c
    ${PROTOCOL_DIR}/fractional-scale-v1-protocol.c
    ${PROTOCOL_DIR}/relative-pointer-unstable-v1-protocol.c
    ${PROTOCOL_DIR}/android-wlegl-protocol.c
    ${PROTOCOL_DIR}/wlr-layer-shell-unstable-v1-protocol.c
    ${PROTOCOL_DIR}/linux-explicit-synchronization-unstable-v1-protocol.c
)

# ---------------------------------------------------------------------------
# Include directories
# ---------------------------------------------------------------------------

target_include_directories(wayland-compositor PRIVATE
    ${COMPOSITOR_SRC}
    ${PROTOCOL_DIR}
    ${WAYLAND_INCLUDE}
    ${DMABUF_REPORT_INCLUDE}
)

# ---------------------------------------------------------------------------
# Compile definitions
# ---------------------------------------------------------------------------

target_compile_definitions(wayland-compositor PRIVATE
    $<$<STREQUAL:${ANDROID_ABI},x86_64>:SYS_memfd_create=319>
    $<$<STREQUAL:${ANDROID_ABI},x86>:SYS_memfd_create=356>
)

target_compile_options(wayland-compositor PRIVATE
    -DANDROID
    -std=gnu11
    -fPIC
)

# ---------------------------------------------------------------------------
# Link dependencies
# ---------------------------------------------------------------------------

target_link_libraries(wayland-compositor PRIVATE
    wayland-server
    ffi
    EGL
    GLESv2
    log
    android
)
