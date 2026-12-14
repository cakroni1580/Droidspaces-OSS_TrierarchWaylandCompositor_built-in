
# Droidspaces - Wayland compositor CMake build
#
# Builds:
#   libtrierarch-wayland-host.so  <- Trierarch source, including renderer.c
#   libwayland-compositor.so      <- Droidspaces JNI bridge
#
# Copyright (C) 2026 ravindu644
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22.1)
project(droidspaces-wayland C)

# --------------------------------------------------
# Source directories
# --------------------------------------------------

set(TRIERARCH_ROOT
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../third_party/trierarch"
)

set(COMPOSITOR_SRC
    "${TRIERARCH_ROOT}/wayland-host/src"
)

set(JNILIBS_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../jniLibs/${ANDROID_ABI}"
)

# --------------------------------------------------
# Wayland headers and generated protocol sources
# Follow Trierarch Android.mk layout.
# --------------------------------------------------

set(WAYLAND_INSTALL
    "${TRIERARCH_ROOT}/build/wayland-install"
)

set(WAYLAND_INCLUDE
    "${WAYLAND_INSTALL}/include"
)

set(PROTOCOL_DIR
    "${TRIERARCH_ROOT}/protocol/generated"
)

# Fallback for the current external wayland-scanner layout.
if(NOT EXISTS "${PROTOCOL_DIR}/xdg-shell-protocol.c")
    set(PROTOCOL_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../third_party/wayland-scanner/src/protocol"
    )
endif()

if(NOT EXISTS "${WAYLAND_INCLUDE}/wayland-server-core.h")
    set(WAYLAND_INCLUDE
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../third_party/wayland-scanner/src/include"
    )
endif()

set(DMABUF_REPORT_INCLUDE
    "${TRIERARCH_ROOT}/dmabuf-device-report/include"
)

# --------------------------------------------------
# Prebuilt dependencies
# These remain imported; Trierarch host is NOT imported.
# --------------------------------------------------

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

# --------------------------------------------------
# Trierarch protocol source files
# Mirrors Android.mk LOCAL_SRC_FILES.
# --------------------------------------------------

set(TRIERARCH_PROTOCOL_SOURCES
    "${PROTOCOL_DIR}/xdg-shell-protocol.c"
    "${PROTOCOL_DIR}/linux-dmabuf-v1-protocol.c"
    "${PROTOCOL_DIR}/single-pixel-buffer-v1-protocol.c"
    "${PROTOCOL_DIR}/viewporter-protocol.c"
    "${PROTOCOL_DIR}/pointer-constraints-protocol.c"
    "${PROTOCOL_DIR}/presentation-time-protocol.c"
    "${PROTOCOL_DIR}/xdg-output-unstable-v1-protocol.c"
    "${PROTOCOL_DIR}/xdg-decoration-unstable-v1-protocol.c"
    "${PROTOCOL_DIR}/fractional-scale-v1-protocol.c"
    "${PROTOCOL_DIR}/relative-pointer-unstable-v1-protocol.c"
    "${PROTOCOL_DIR}/android-wlegl-protocol.c"
    "${PROTOCOL_DIR}/wlr-layer-shell-unstable-v1-protocol.c"
    "${PROTOCOL_DIR}/linux-explicit-synchronization-unstable-v1-protocol.c"
)

# --------------------------------------------------
# Trierarch host source files
# IMPORTANT: renderer.c is now compiled from source.
# --------------------------------------------------

set(TRIERARCH_HOST_SOURCES
    # Local renderer sources (same directory as CMakeLists.txt)
    renderer.c
    output.c

    
    # Remaining Trierarch sources
    "${COMPOSITOR_SRC}/surface.c"
    "${COMPOSITOR_SRC}/compositor.c"
    "${COMPOSITOR_SRC}/dmabuf_feedback_device.c"
    "${COMPOSITOR_SRC}/dmabuf_feedback_path.c"
    "${COMPOSITOR_SRC}/vulkan_presenter.c"
    "${COMPOSITOR_SRC}/seat.c"
    "${COMPOSITOR_SRC}/keycode_map.c"
    "${COMPOSITOR_SRC}/pointer_constraints.c"
    "${COMPOSITOR_SRC}/presentation.c"
    "${COMPOSITOR_SRC}/buffer_shm.c"
    "${COMPOSITOR_SRC}/linux_dmabuf.c"
    "${COMPOSITOR_SRC}/egl_buffer.c"
    "${COMPOSITOR_SRC}/single_pixel_buffer.c"
    "${COMPOSITOR_SRC}/viewporter.c"
    "${COMPOSITOR_SRC}/subcompositor.c"
    "${COMPOSITOR_SRC}/xdg_shell.c"
    "${COMPOSITOR_SRC}/xdg_output.c"
    "${COMPOSITOR_SRC}/xdg_decoration.c"
    "${COMPOSITOR_SRC}/protocol_stubs.c"
    "${COMPOSITOR_SRC}/jni_bridge.c"
    "${COMPOSITOR_SRC}/layer_shell.c"
    "${COMPOSITOR_SRC}/explicit_sync.c"
    "${COMPOSITOR_SRC}/tvg_scanout.c"
)

# --------------------------------------------------
# Build Trierarch host shared library from source.
# Replaces the old IMPORTED trierarch-wayland-host.
# --------------------------------------------------

add_library(trierarch-wayland-host SHARED
    ${TRIERARCH_HOST_SOURCES}
    ${TRIERARCH_PROTOCOL_SOURCES}
)

target_include_directories(trierarch-wayland-host PRIVATE
    "${COMPOSITOR_SRC}"
    "${PROTOCOL_DIR}"
    "${WAYLAND_INCLUDE}"
    "${DMABUF_REPORT_INCLUDE}"
     "${TRIERARCH_HOST_SOURCES}/server_internal.h"
)

target_compile_definitions(trierarch-wayland-host PRIVATE
    ANDROID
    $<$<STREQUAL:${ANDROID_ABI},x86_64>:SYS_memfd_create=319>
    $<$<STREQUAL:${ANDROID_ABI},x86>:SYS_memfd_create=356>
)

target_compile_options(trierarch-wayland-host PRIVATE
    -std=gnu11
    -fPIC
)

target_link_libraries(trierarch-wayland-host PRIVATE
    wayland-server
    ffi
    EGL
    GLESv2
    log
    android
)

# --------------------------------------------------
# Droidspaces JNI bridge
# --------------------------------------------------

add_library(wayland-compositor SHARED
    jni_bridge.c
)

target_include_directories(wayland-compositor PRIVATE
    "${COMPOSITOR_SRC}"
    "${PROTOCOL_DIR}"
    "${WAYLAND_INCLUDE}"
    "${DMABUF_REPORT_INCLUDE}"
)

target_compile_definitions(wayland-compositor PRIVATE
    ANDROID
    $<$<STREQUAL:${ANDROID_ABI},x86_64>:SYS_memfd_create=319>
    $<$<STREQUAL:${ANDROID_ABI},x86>:SYS_memfd_create=356>
)

target_compile_options(wayland-compositor PRIVATE
    -std=gnu11
    -fPIC
)

target_link_libraries(wayland-compositor PRIVATE
    trierarch-wayland-host
    wayland-server
    ffi
    EGL
    GLESv2
    log
    android
)
