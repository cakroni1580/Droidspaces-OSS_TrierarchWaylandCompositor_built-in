/*
 * Droidspaces v7 - Wayland compositor socket integration
 *
 * Bridges the Android compositor socket directly into the container.
 * Enables read/write access for root and regular container users.
 *
 * Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#define _GNU_SOURCE
#include "droidspaces.h"

#include "internal.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <sys/wait.h>

/*
 * Context:
 * Renderer environment is stored by Android SharedPreferences in:
 * /data/data/com.droidspaces.app/shared_prefs/
 * wayland_runtime_settings.xml
 *
 * Read only the renderer_environment string. Do not replace the
 * existing Wayland/container environment with a new environment.
 */

#define DS_RENDERER_PREFS_XML \
    "/data/data/com.droidspaces.app/shared_prefs/wayland_runtime_settings.xml"

#define DS_RENDERER_XML_MAX (64 * 1024)

static char *ds_trim(char *str) {
    while (*str && isspace((unsigned char)*str))
        str++;

    char *end = str + strlen(str);

    while (end > str && isspace((unsigned char)end[-1]))
        *--end = '\0';

    return str;
}
/*
 * CONTEXT NOTE:
 * VirGL binaries and libraries are deployed and executed by the
 * Android host controller. wayland.c must never bind those payloads
 * into Debian.
 *
 * Only the host server runtime directory is exposed to the guest.
 */
#define DS_VIRGL_RUNTIME_SOURCE DS_APP_DST "/virgl-run"
#define DS_VIRGL_RUNTIME_TARGET "run/wayland/socket"
#define DS_VIRGL_VTEST_SOCKET_SOURCE DS_APP_DST "/wayland/runtime/tvgd.sock"
#define DS_VIRGL_VTEST_SOCKET_TARGET "run/wayland/socket/tvgd.sock"
#define DS_IME_BRIDGE_NAME "trierarch-wayland-ime-bridge"
#define DS_DMABUF_REPORT_NAME "trierarch-dmabuf-device-report"

#define DS_DMABUF_FEEDBACK_SOCKET_SOURCE \
    DS_APP_DST "/wayland/runtime/dmabuf-feedback.sock"

#define DS_DMABUF_FEEDBACK_SOCKET_TARGET \
    "run/wayland/dmabuf-feedback.sock"
/*
 * Read graphics_renderer directly from Android SharedPreferences.
 *
 * Return:
 *   1 = virgl selected
 *   0 = another renderer selected
 *  -1 = preference unavailable or invalid
 */
static int ds_is_virgl_renderer_selected(void) {
    FILE *file = fopen(DS_RENDERER_PREFS_XML, "r");

    if (!file) {
        ds_log("[Wayland][VirGL] cannot open renderer preferences: %s",
                strerror(errno));
        return -1;
    }

    char xml[DS_RENDERER_XML_MAX];

    size_t length = fread(xml, 1, sizeof(xml) - 1, file);
    int read_error = ferror(file);
    int extra = fgetc(file);

    fclose(file);

    if (read_error || extra != EOF) {
        ds_log("[Wayland][VirGL] invalid or oversized preferences XML");
        return -1;
    }

    xml[length] = '\0';

    const char *tag =
        "<string name=\"graphics_renderer\">";

    char *content = strstr(xml, tag);

    if (!content) {
        ds_log("[Wayland][VirGL] graphics_renderer preference not found");
        return -1;
    }

    content += strlen(tag);

    char *end = strstr(content, "</string>");

    if (!end) {
        ds_log("[Wayland][VirGL] graphics_renderer entry incomplete");
        return -1;
    }

    *end = '\0';

    char *renderer = ds_trim(content);
    int selected = strcmp(renderer, "virgl") == 0;

    ds_log("[Wayland][VirGL] selected renderer: %s", renderer);

    return selected ? 1 : 0;
}

static void ds_unmount_virgl_vtest_socket(void) {
    if (umount2(DS_VIRGL_VTEST_SOCKET_TARGET, MNT_DETACH) == 0) {
        ds_log("[Wayland][VirGL] vtest socket unmounted");
    } else if (errno != EINVAL && errno != ENOENT) {
        ds_warn("[Wayland][VirGL] vtest socket unmount failed: %s",
                strerror(errno));
    }
}
static void ds_unmount_virgl_runtime(void) {
    // Child socket mount must be detached before its parent directory.
    ds_unmount_virgl_vtest_socket();

    if (umount2(DS_VIRGL_RUNTIME_TARGET, MNT_DETACH) == 0) {
        ds_log("[Wayland][VirGL] runtime directory unmounted");
    } else if (errno != EINVAL && errno != ENOENT) {
        ds_log("[Wayland][VirGL] runtime unmount failed: %s",
                strerror(errno));
    }
}

/*
 * Expose the Android-side VirGL server sockets to Debian.
 *
 * The source directory must already exist. Its contents are created
 * by the Android host controller, not by the container setup code.
 */
static int ds_setup_virgl_runtime(void) {
    int selected = ds_is_virgl_renderer_selected();

    /*
     * CONTEXT NOTE:
     * Unknown preference is not an explicit renderer switch.
     * Preserve an existing runtime mount when SharedPreferences
     * cannot be read or contains invalid data.
     */
    if (selected < 0) {
        ds_warn("[Wayland][VirGL] renderer selection unknown; "
                "existing runtime mount preserved");
        return 0;
    }

    /*
     * Only an explicit non-VirGL selection detaches the old mount.
     */
    if (selected == 0) {
        ds_unmount_virgl_runtime();

        ds_log("[Wayland][VirGL] runtime mount skipped");
        return 0;
    }

    struct stat source_st;

    if (stat(DS_VIRGL_RUNTIME_SOURCE, &source_st) < 0 ||
        !S_ISDIR(source_st.st_mode)) {
        ds_log("[Wayland][VirGL] host runtime directory unavailable: %s",
                DS_VIRGL_RUNTIME_SOURCE);
        return -1;
    }

    ds_log("[Wayland][VirGL] validating host runtime directory: %s",
       DS_VIRGL_RUNTIME_SOURCE);

    /*
     * Remove an existing mount before creating a fresh one.
     * This prevents duplicate mount stacking on repeated setup.
     */
    ds_unmount_virgl_runtime();

    if (mkdir_p(DS_VIRGL_RUNTIME_TARGET, 0777) < 0) {
        ds_log("[Wayland][VirGL] cannot create runtime mountpoint: %s",
                strerror(errno));
        return -1;
    }

    if (mount(DS_VIRGL_RUNTIME_SOURCE,
              DS_VIRGL_RUNTIME_TARGET,
              NULL,
              MS_BIND,
              NULL) < 0) {
        ds_log("[Wayland][VirGL] runtime directory bind failed: %s -> %s: %s",
                DS_VIRGL_RUNTIME_SOURCE,
                DS_VIRGL_RUNTIME_TARGET,
                strerror(errno));
        return -1;
    }

    struct stat mounted_st;

    if (stat(DS_VIRGL_RUNTIME_TARGET, &mounted_st) < 0 ||
        !S_ISDIR(mounted_st.st_mode)) {
        ds_warn("[Wayland][VirGL] mounted runtime directory verification failed");
        umount2(DS_VIRGL_RUNTIME_TARGET, MNT_DETACH);
        return -1;
    }

    ds_log("[Wayland][VirGL] host runtime exposed: %s -> /%s",
           DS_VIRGL_RUNTIME_SOURCE,
           DS_VIRGL_RUNTIME_TARGET);
    struct stat vtest_st;

    if (stat(DS_VIRGL_VTEST_SOCKET_SOURCE, &vtest_st) < 0) {
        ds_warn("[Wayland][VirGL] primary vtest socket unavailable: %s: %s",
                DS_VIRGL_VTEST_SOCKET_SOURCE,
                strerror(errno));
        ds_unmount_virgl_runtime();
        return -1;
    }

    if (!S_ISSOCK(vtest_st.st_mode)) {
        ds_warn("[Wayland][VirGL] primary vtest endpoint is not a Unix socket");
        ds_unmount_virgl_runtime();
        return -1;
    }
    if ((vtest_st.st_mode & 0777) != 0666) {
        ds_warn(
            "[Wayland][VirGL] vtest socket permission must be 0666; actual=%04o",
            vtest_st.st_mode & 07777
        );

        ds_unmount_virgl_runtime();
        return -1;
    }

    if (ds_bind_mount_socket(
            DS_VIRGL_VTEST_SOCKET_SOURCE,
            DS_VIRGL_VTEST_SOCKET_TARGET,
            0,
            "VirGL vtest") < 0) {
        ds_warn("[Wayland][VirGL] primary vtest socket bind failed");

        ds_unmount_virgl_runtime();
        return -1;
    }

    struct stat guest_vtest_st;

    if (stat(DS_VIRGL_VTEST_SOCKET_TARGET, &guest_vtest_st) < 0 ||
        !S_ISSOCK(guest_vtest_st.st_mode)) {
        ds_warn("[Wayland][VirGL] guest vtest socket verification failed");

        ds_unmount_virgl_runtime();
        return -1;
    }

    ds_log(
        "[Wayland][VirGL] primary vtest socket exposed: %s -> /%s mode=%04o",
        DS_VIRGL_VTEST_SOCKET_SOURCE,
        DS_VIRGL_VTEST_SOCKET_TARGET,
        guest_vtest_st.st_mode & 07777
    );

    return 0;
}
/*
 * CONTEXT NOTE:
 * APK executables must not be executed through the Android app-data
 * bind mount because container processes can encounter ENOKEY.
 *
 * The IME bridge is staged into /run/wayland/ime/bin because it is
 * SHM-only runtime state. The DMA-BUF reporter remains in /usr/bin.
 */
static int ds_stage_ime_binary(const char *name, int required) {
    char source[PATH_MAX];
    char destination[PATH_MAX];
    char temporary[PATH_MAX];
    char destination_dir[PATH_MAX];

    int runtime_ime = strcmp(name, DS_IME_BRIDGE_NAME) == 0;

    int n = snprintf(source, sizeof(source),
                     "%s/wayland/runtime/ime/%s",
                     DS_APP_SRC, name);

    if (n < 0 || (size_t)n >= sizeof(source)) {
        ds_warn("[Wayland][IME] source path too long: %s", name);
        return -1;
    }

    n = snprintf(destination, sizeof(destination),
                 runtime_ime
                     ? "run/wayland/ime/bin/%s"
                     : "usr/bin/%s",
                 name);

    if (n < 0 || (size_t)n >= sizeof(destination)) {
        ds_warn("[Wayland][IME] destination path too long: %s", name);
        return -1;
    }

    n = snprintf(destination_dir, sizeof(destination_dir),
                 "%s",
                 runtime_ime ? "run/wayland/ime/bin" : "usr/bin");

    if (n < 0 || (size_t)n >= sizeof(destination_dir)) {
        ds_warn("[Wayland][IME] destination directory path too long");
        return -1;
    }

    n = snprintf(temporary, sizeof(temporary),
                 "%s/.%s.tmp.%ld",
                 destination_dir, name, (long)getpid());

    if (n < 0 || (size_t)n >= sizeof(temporary)) {
        ds_warn("[Wayland][IME] temporary path too long: %s", name);
        return -1;
    }

    int input = open(source, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);

    if (input < 0) {
        if (!required && errno == ENOENT) {
            ds_log("[Wayland][IME] optional binary not installed: %s",
                   source);
            return 0;
        }

        ds_warn("[Wayland][IME] cannot open APK binary %s: %s",
                source, strerror(errno));
        return -1;
    }

    struct stat source_st;

    if (fstat(input, &source_st) < 0 ||
        !S_ISREG(source_st.st_mode) ||
        !(source_st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH))) {
        ds_warn("[Wayland][IME] invalid or non-executable source: %s",
                source);
        close(input);
        return -1;
    }

    if (mkdir_p(destination_dir, 0755) < 0) {
        ds_warn("[Wayland][IME] cannot create staging directory %s: %s",
                destination_dir, strerror(errno));
        close(input);
        return -1;
    }

    int output = open(temporary,
                      O_WRONLY | O_CREAT | O_TRUNC |
                      O_CLOEXEC | O_NOFOLLOW,
                      0755);

    if (output < 0) {
        ds_warn("[Wayland][IME] cannot create staging file %s: %s",
                temporary, strerror(errno));
        close(input);
        return -1;
    }

    char buffer[16384];
    int failed = 0;

    for (;;) {
        ssize_t bytes = read(input, buffer, sizeof(buffer));

        if (bytes == 0)
            break;

        if (bytes < 0) {
            if (errno == EINTR)
                continue;

            ds_warn("[Wayland][IME] source read failed for %s: %s",
                    name, strerror(errno));
            failed = 1;
            break;
        }

        ssize_t offset = 0;

        while (offset < bytes) {
            ssize_t written = write(output,
                                    buffer + offset,
                                    (size_t)(bytes - offset));

            if (written < 0 && errno == EINTR)
                continue;

            if (written <= 0) {
                ds_warn("[Wayland][IME] staging write failed for %s: %s",
                        name, strerror(errno));
                failed = 1;
                break;
            }

            offset += written;
        }

        if (failed)
            break;
    }

    if (!failed && fchmod(output, 0755) < 0) {
        ds_warn("[Wayland][IME] chmod failed for %s: %s",
                name, strerror(errno));
        failed = 1;
    }

    if (!failed && fsync(output) < 0) {
        ds_warn("[Wayland][IME] fsync failed for %s: %s",
                name, strerror(errno));
        failed = 1;
    }

    if (close(output) < 0)
        failed = 1;

    close(input);

    if (failed) {
        unlink(temporary);
        return -1;
    }

    if (rename(temporary, destination) < 0) {
        ds_warn("[Wayland][IME] cannot install %s: %s",
                destination, strerror(errno));
        unlink(temporary);
        return -1;
    }

    struct stat installed_st;

    if (stat(destination, &installed_st) < 0 ||
        !S_ISREG(installed_st.st_mode) ||
        !(installed_st.st_mode & S_IXUSR)) {
        ds_warn("[Wayland][IME] staged binary verification failed: %s",
                destination);
        unlink(destination);
        return -1;
    }

    ds_log("[Wayland][IME] binary staged: %s -> /%s size=%lld mode=%04o",
           source,
           destination,
           (long long)installed_st.st_size,
           installed_st.st_mode & 07777);

    return 0;
}
/*
 * CONTEXT NOTE:
 * IME executables are staged into the container rootfs.
 *
 * Do not bind-mount DS_IME_RUNTIME_SOURCE:
 * Android app-data ext4 returns ENOKEY when container processes
 * attempt to read or execute files through that bind mount.
 *
 * Runtime sockets, state and logs belong to /run/wayland/ime,
 * which must reside on the container's writable runtime filesystem.
 */
static int ds_setup_ime_runtime(void) {
    const char *buffer_mode = getenv("TRIERARCH_BUFFER");
    int use_shm = buffer_mode &&
                  strcmp(buffer_mode, "shm") == 0;

    /*
     * CONTEXT NOTE:
     * The IME bridge is installed only for SHM.
     * DMA-BUF must not stage or activate the IME bridge.
     */
    if (use_shm) {
        if (ds_stage_ime_binary(DS_IME_BRIDGE_NAME, 1) < 0) {
            ds_warn("[Wayland][IME] bridge staging failed");
            return -1;
        }

        if (mkdir_p("run/wayland/ime", 0777) < 0) {
            ds_warn("[Wayland][IME] runtime directory creation failed");
            return -1;
        }

        if (chmod("run/wayland/ime", 0777) < 0) {
            ds_warn("[Wayland][IME] runtime directory chmod failed");
            return -1;
        }

        ds_log("[Wayland][IME] SHM bridge installed");
        return 0;
    }

    /*
     * CONTEXT NOTE:
     * DMA-BUF mode stages only the optional device reporter.
     * No IME executable or IME runtime directory is required.
     */
    if (ds_stage_ime_binary(DS_DMABUF_REPORT_NAME, 0) < 0) {
        ds_warn("[Wayland][DMA-BUF] reporter staging failed");
        return -1;
    }

    ds_log("[Wayland][DMA-BUF] reporter staged");
    return 0;
}
/*
 * CONTEXT NOTE:
 * dmabuf-feedback.sock is an IPC socket created by the Android-side
 * runtime. It is not the DMA-BUF device reporter executable.
 *
 * Expose it only when the host has already created a valid Unix socket.
 * Do not create a regular file as a substitute for the socket.
 */
static int ds_setup_dmabuf_feedback_socket(void) {
    struct stat socket_st;

    if (stat(DS_DMABUF_FEEDBACK_SOCKET_SOURCE, &socket_st) < 0) {
        ds_warn("[Wayland][DMA-BUF] feedback socket unavailable: %s: %s",
                DS_DMABUF_FEEDBACK_SOCKET_SOURCE,
                strerror(errno));
        return -1;
    }

    if (!S_ISSOCK(socket_st.st_mode)) {
        ds_warn("[Wayland][DMA-BUF] feedback endpoint is not a Unix socket: %s",
                DS_DMABUF_FEEDBACK_SOCKET_SOURCE);
        return -1;
    }

    if (ds_bind_mount_socket(
            DS_DMABUF_FEEDBACK_SOCKET_SOURCE,
            DS_DMABUF_FEEDBACK_SOCKET_TARGET,
            0,
            "DMA-BUF feedback") < 0) {
        ds_warn("[Wayland][DMA-BUF] feedback socket bind failed");
        return -1;
    }

    ds_log("[Wayland][DMA-BUF] feedback socket exposed: %s -> /%s",
           DS_DMABUF_FEEDBACK_SOCKET_SOURCE,
           DS_DMABUF_FEEDBACK_SOCKET_TARGET);

    return 0;
}
/*
 * CONTEXT NOTE:
 * Called from internal_boot() after pivot_root() and after
 * setup_hardware_access(), but before ds_env_boot_setup().
 *
 * TRIERARCH_BUFFER is read from the renderer environment loaded
 * by ds_setup_wayland_socket() before pivot_root().
 *
 * The reporter is a one-shot guest process. Wait for completion
 * so the device report reaches the host before guest init starts.
 */
int ds_start_dmabuf_device_report(void) {
    const char *buffer_mode = getenv("TRIERARCH_BUFFER");

    /*
     * CONTEXT NOTE:
     * SHM does not require DMA-BUF device reporting.
     * Missing or non-SHM mode uses the DMA-BUF default.
     */
    if (buffer_mode && strcmp(buffer_mode, "shm") == 0) {
        return 0;
    }

    const char *reporter =
        "/usr/bin/" DS_DMABUF_REPORT_NAME;
    const char *socket =
        "/run/wayland/dmabuf-feedback.sock";

    struct stat st;

    if (stat(reporter, &st) < 0) {
        ds_warn("[Wayland][DMA-BUF] reporter stat failed: %s: %s",
                reporter, strerror(errno));
        return -1;
    }

    if (!S_ISREG(st.st_mode) ||
        !(st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH))) {
        ds_warn("[Wayland][DMA-BUF] reporter is not an executable regular file: %s",
                reporter);
        return -1;
    }

    if (stat(socket, &st) < 0) {
        ds_warn("[Wayland][DMA-BUF] feedback socket stat failed: %s: %s",
                socket, strerror(errno));
        return -1;
    }

    if (!S_ISSOCK(st.st_mode)) {
        ds_warn("[Wayland][DMA-BUF] feedback endpoint is not a Unix socket: %s",
                socket);
        return -1;
    }

    ds_log("[Wayland][DMA-BUF] executing device reporter: %s",
           reporter);

    pid_t pid = fork();

    if (pid < 0) {
        ds_warn("[Wayland][DMA-BUF] reporter fork failed: %s",
                strerror(errno));
        return -1;
    }

    if (pid == 0) {
        /*
         * CONTEXT NOTE:
         * execv() requires mutable char * entries in argv.
         * Copy const paths into local writable arrays instead of
         * discarding their const qualifiers with pointer casts.
         */
        char reporter_arg[PATH_MAX];
        char socket_arg[PATH_MAX];

        int reporter_len = snprintf(
            reporter_arg,
            sizeof(reporter_arg),
            "%s",
            reporter
        );

        int socket_len = snprintf(
            socket_arg,
            sizeof(socket_arg),
            "%s",
            socket
        );

        if (reporter_len < 0 ||
            (size_t)reporter_len >= sizeof(reporter_arg) ||
            socket_len < 0 ||
            (size_t)socket_len >= sizeof(socket_arg)) {
            _exit(126);
        }

        char *const argv[] = {
            reporter_arg,
            "--socket",
            socket_arg,
            NULL
        };

        execv(reporter_arg, argv);
        _exit(127);
    }

    int status;
    pid_t waited;

    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);

    if (waited < 0) {
        ds_warn("[Wayland][DMA-BUF] waitpid failed: %s",
                strerror(errno));
        return -1;
    }

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (WIFEXITED(status)) {
            ds_warn("[Wayland][DMA-BUF] reporter exited with status %d",
                    WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            ds_warn("[Wayland][DMA-BUF] reporter terminated by signal %d",
                    WTERMSIG(status));
        } else {
            ds_warn("[Wayland][DMA-BUF] reporter ended abnormally");
        }

        return -1;
    }

    ds_log("[Wayland][DMA-BUF] device report completed successfully");

    return 0;
}
/*
 * Decode XML entities produced by Android SharedPreferences.
 * In particular, &#10; becomes a real newline.
 */
static void ds_decode_xml_entities(char *str) {
    char *src = str;
    char *dst = str;

    while (*src) {
        if (strncmp(src, "&#10;", 5) == 0) {
            *dst++ = '\n';
            src += 5;
        } else if (strncmp(src, "&#13;", 5) == 0) {
            *dst++ = '\r';
            src += 5;
        } else if (strncmp(src, "&#9;", 4) == 0) {
            *dst++ = '\t';
            src += 4;
        } else if (strncmp(src, "&amp;", 5) == 0) {
            *dst++ = '&';
            src += 5;
        } else if (strncmp(src, "&lt;", 4) == 0) {
            *dst++ = '<';
            src += 4;
        } else if (strncmp(src, "&gt;", 4) == 0) {
            *dst++ = '>';
            src += 4;
        } else if (strncmp(src, "&quot;", 6) == 0) {
            *dst++ = '"';
            src += 6;
        } else if (strncmp(src, "&apos;", 6) == 0) {
            *dst++ = '\'';
            src += 6;
        } else {
            *dst++ = *src++;
        }
    }

    *dst = '\0';
}

/*
 * Only accept renderer-related variables generated by
 * RendererSettingWayland.kt.
 *
 * This prevents arbitrary XML content from becoming environment
 * variables inside the container.
 */
static int ds_is_renderer_env_key(const char *key) {
    static const char *allowed[] = {
        "TRIERARCH_RENDERER",
        "TRIERARCH_BUFFER",
        "LIBGL_ALWAYS_SOFTWARE",
        "GALLIUM_DRIVER",
        "MESA_LOADER_DRIVER_OVERRIDE",
        "VTEST_SOCKET_NAME",
        "VTEST_RENDERER_SOCKET_NAME",
        "TRIERARCH_TVG_SOCKET",
        "VN_DEBUG",
        "TURNIP_KMD",
        "FD_FORCE_KGSL",
        "KWIN_COMPOSE",
        "WLR_RENDERER",
        "QT_QUICK_BACKEND",
    };

    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        if (strcmp(key, allowed[i]) == 0)
            return 1;
    }

    return 0;
}

/*
 * CONTEXT NOTE:
 * RendererSettingWayland owns the complete renderer-managed
 * environment block. Values are applied exactly as generated.
 *
 * Unrelated environment variables are never modified.
 */
static int ds_set_renderer_env(const char *key, const char *value) {
    return setenv(key, value, 1);
}
/*
 * CONTEXT NOTE:
 * Renderer switching must not inherit stale variables from
 * a previously selected renderer.
 *
 * Only keys owned by RendererSettingWayland are cleared.
 * All unrelated container environment variables remain intact.
 */
static void ds_clear_renderer_environment(void) {
    static const char *managed[] = {
        "TRIERARCH_RENDERER",
        "TRIERARCH_BUFFER",

        "LIBGL_ALWAYS_SOFTWARE",
        "GALLIUM_DRIVER",
        "MESA_LOADER_DRIVER_OVERRIDE",

        "VTEST_SOCKET_NAME",
        "VTEST_RENDERER_SOCKET_NAME",

        "TRIERARCH_TVG_SOCKET",
        "VN_DEBUG",

        "TURNIP_KMD",
        "FD_FORCE_KGSL",

        "QT_QUICK_BACKEND",

        "KWIN_COMPOSE",
        "WLR_RENDERER",
    };

    for (size_t i = 0; i < sizeof(managed) / sizeof(managed[0]); i++) {
        if (unsetenv(managed[i]) < 0) {
            ds_warn("[Wayland] failed to clear renderer variable %s: %s",
                    managed[i], strerror(errno));
        }
    }
}

static int ds_load_renderer_environment(void) {
    FILE *file = fopen(DS_RENDERER_PREFS_XML, "r");

    if (!file) {
        ds_warn("[Wayland] renderer preferences unavailable: %s: %s",
                DS_RENDERER_PREFS_XML, strerror(errno));
        return -1;
    }

    char xml[DS_RENDERER_XML_MAX];

    size_t length = fread(xml, 1, sizeof(xml) - 1, file);
    int read_error = ferror(file);
    int extra = fgetc(file);

    fclose(file);

    if (read_error || extra != EOF) {
        ds_warn("[Wayland] renderer preferences unreadable "
                "or exceed %d bytes", DS_RENDERER_XML_MAX);
        return -1;
    }

    xml[length] = '\0';

    const char *tag = "<string name=\"renderer_environment\">";
    char *content = strstr(xml, tag);

    if (!content) {
        ds_warn("[Wayland] renderer_environment entry not found");
        return -1;
    }

    content += strlen(tag);

    char *end = strstr(content, "</string>");

    if (!end) {
        ds_warn("[Wayland] renderer_environment XML entry is incomplete");
        return -1;
    }

    *end = '\0';
    ds_decode_xml_entities(content);
    /*
     * CONTEXT NOTE:
     * Clear stale renderer variables only after a valid
     * renderer_environment entry has been located.
     *
     * If preferences are unavailable or malformed,
     * the existing process environment is preserved.
     */
    ds_clear_renderer_environment();

    int applied = 0;
    char *saveptr = NULL;

    for (char *line = strtok_r(content, "\n", &saveptr);
         line != NULL;
         line = strtok_r(NULL, "\n", &saveptr)) {

        line = ds_trim(line);

        /* Ignore block markers and empty lines. */
        if (!*line || *line == '#')
            continue;

        char *separator = strchr(line, '=');

        if (!separator)
            continue;

        *separator = '\0';

        char *key = ds_trim(line);
        char *value = ds_trim(separator + 1);

        if (!*key || !*value)
            continue;

        if (!ds_is_renderer_env_key(key)) {
            ds_warn("[Wayland] ignored unsupported renderer variable: %s",
                    key);
            continue;
        }

        if (ds_set_renderer_env(key, value) < 0) {
            ds_warn("[Wayland] failed to set %s: %s",
                    key, strerror(errno));
            continue;
        }

        ds_log("[Wayland] renderer environment applied: %s=%s",
               key, value);

        applied++;
    }

    ds_log("[Wayland] renderer environment loaded: %d variable(s)",
           applied);

    return applied;
}

int ds_setup_wayland_socket(void) {
  const char *runtime_src = DS_APP_SRC;
  const char *runtime_dst = DS_APP_DST;
  struct stat st;

  /*
   * Context: Expose the complete Android app-private runtime directory.
   *
   * This function runs before pivot_root(), while the original Android
   * root is still accessible.
   */
  if (stat(runtime_src, &st) < 0 || !S_ISDIR(st.st_mode)) {
    ds_warn("[Wayland] Android runtime directory unavailable: %s",
            runtime_src);
  } else if (mkdir_p(runtime_dst, 0700) < 0) {
    ds_warn("[Wayland] failed to create runtime mountpoint %s: %s",
            runtime_dst, strerror(errno));
  } else if (mount(runtime_src, runtime_dst, NULL, MS_BIND, NULL) < 0) {
    ds_warn("[Wayland] failed to expose Android runtime directory: %s",
            strerror(errno));
  } else {
    ds_log("[Wayland] runtime directory exposed: %s -> /%s",
           runtime_src, runtime_dst);
  }

  /* Verify that the compositor socket exists and is a Unix socket. */
  if (stat(DS_WL_SRC_SOCKET, &st) != 0 || !S_ISSOCK(st.st_mode)) {
    ds_warn("[Wayland] compositor socket unavailable at %s",
            DS_WL_SRC_SOCKET);
    ds_warn("[Wayland] Is the Wayland compositor running in the Droidspaces app?");
    return -1;
  }

  /*
   * Context note:
   * The socket inode belongs to the Android compositor.
   * Do not chown it to container UID 0 or 1000 because those IDs
   * do not necessarily correspond to Android host IDs.
   *
   * Grant read/write permission through mode bits so both root and
   * regular container users can connect to the Wayland socket.
   */
  if ((st.st_mode & 0777) != 0666) {
    if (chmod(DS_WL_SRC_SOCKET, 0666) < 0) {
      ds_warn("[Wayland] failed to set socket permissions to 0666: %s",
              strerror(errno));
      return -1;
    }

    ds_log("[Wayland] socket permissions updated to 0666");
  }

  if (mkdir_p("run/wayland", 0777) < 0) {
      ds_warn("[Wayland] failed to create /run/wayland: %s",
              strerror(errno));
  return -1;
  }

  /*
   * Stage the socket into the container.
   * Ownership is intentionally not forced to UID 0.
   */
  if (ds_bind_mount_socket(DS_WL_SRC_SOCKET,
                          DS_WL_CONTAINER_SOCKET,
                          0, "Wayland") < 0)
  return -1;

  ds_log("[Wayland] socket staged: %s -> %s",
         DS_WL_SRC_SOCKET, DS_WL_CONTAINER_SOCKET);

  /*
   * Context note:
   * /run/wayland is shared by root and regular container users.
   * Allow traversal and file creation for both UID 0 and UID 1000.
   */
  if (chmod("run/wayland", 0777) < 0) {
    ds_warn("[Wayland] failed to chmod /run/wayland to 0777: %s",
            strerror(errno));
  } else {
    struct stat runtime_st;
    if (stat("run/wayland", &runtime_st) == 0) {
      ds_log("[Wayland] socket directory permissions: %04o uid=%d gid=%d",
             runtime_st.st_mode & 07777,
             (int)runtime_st.st_uid,
             (int)runtime_st.st_gid);
    }
  }

  setenv("QT_QPA_PLATFORM", "wayland", 1);
  setenv("XDG_SESSION_TYPE", "wayland", 1);
  setenv("KWIN_OPENGL_INTERFACE", "egl", 1);
  setenv("WLR_BACKENDS", "wayland", 1);

  /*
   * CONTEXT NOTE:
   * SHM uses nested KWin as the guest compositor.
   * DMA-BUF currently bypasses nested KWin because its startup
   * is not operational in this configuration.
   *
   * DMA-BUF is the default when TRIERARCH_BUFFER is unavailable.
   */
  ds_load_renderer_environment();

  const char *buffer_mode = getenv("TRIERARCH_BUFFER");
  int use_shm = buffer_mode &&
                strcmp(buffer_mode, "shm") == 0;

  if (!buffer_mode || !*buffer_mode) {
      setenv("TRIERARCH_BUFFER", "dmabuf", 1);
  }

  /*
   * SHM:
   * Applications connect to nested KWin.
   *
   * DMA-BUF:
   * Applications connect directly to Trierarch as fallback/default.
   */
  if (use_shm) {
      setenv("WAYLAND_DISPLAY", "wayland-0", 1);
  } else {
      setenv("WAYLAND_DISPLAY",
             "/run/wayland/wayland-trierarch", 1);
  }

  if (ds_setup_virgl_runtime() < 0) {
      ds_warn("[Wayland][VirGL] host socket runtime setup failed");
      return -1;
  }

  if (ds_setup_ime_runtime() < 0) {
      ds_warn("[Wayland] runtime component setup failed");
  }

  if (use_shm) {
      if (ds_setup_wayland_ime() < 0) {
          ds_warn("[Wayland][IME] KWin integration failed");
      }
  }
    
  if (ds_setup_dmabuf_feedback_socket() < 0) {
      ds_warn("[Wayland][DMA-BUF] feedback socket not exposed");
  }

  ds_log("[Wayland] WAYLAND_DISPLAY=/run/wayland/wayland-trierarch");

  return 0;
}
