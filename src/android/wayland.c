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
 * Kedua executable diekspos melalui /usr/local/bin.
 * Socket dan runtime state tetap di /run/wayland.
 */

static int ds_link_ime_binary(const char *name, int required)
{
    const char *bin_dir = "usr/local/bin";

    char source[PATH_MAX];
    char target[PATH_MAX];
    char destination[PATH_MAX];

    /*
     * CONTEXT NOTE:
     * Called before pivot_root(), with cwd inside the guest rootfs.
     *
     * source:      Android host path, used for validation.
     * target:      absolute guest path, stored in the symlink.
     * destination: rootfs-relative path, used to create the link.
     */
    int n = snprintf(source, sizeof(source),
                     "%s/wayland/runtime/ime/%s",
                     DS_APP_SRC, name);

    if (n < 0 || (size_t)n >= sizeof(source)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    n = snprintf(target, sizeof(target),
                 "/%s/wayland/runtime/ime/%s",
                 DS_APP_DST, name);

    if (n < 0 || (size_t)n >= sizeof(target)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    n = snprintf(destination, sizeof(destination),
                 "%s/%s", bin_dir, name);

    if (n < 0 || (size_t)n >= sizeof(destination)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    struct stat st;

    if (stat(source, &st) < 0) {
        if (!required && errno == ENOENT) {
            ds_log("[Wayland][IME] optional binary unavailable: %s",
                   source);
            return 0;
        }

        ds_warn("[Wayland][IME] source stat failed: %s: %s",
                source, strerror(errno));
        return -1;
    }

    if (!S_ISREG(st.st_mode) ||
        !(st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH))) {
        ds_warn("[Wayland][IME] source is not an executable file: %s",
                source);
        errno = EACCES;
        return -1;
    }

    if (mkdir_p(bin_dir, 0755) < 0) {
        ds_warn("[Wayland][IME] cannot create /%s: %s",
                bin_dir, strerror(errno));
        return -1;
    }

    /*
     * CONTEXT NOTE:
     * Keep existing regular files intact.
     * Replace an old symlink only when its target differs.
     */
    if (lstat(destination, &st) == 0) {
        if (!S_ISLNK(st.st_mode)) {
            ds_warn("[Wayland][IME] preserving existing file: /%s",
                    destination);
            errno = EEXIST;
            return -1;
        }

        char existing[PATH_MAX];

        ssize_t len = readlink(destination, existing,
                               sizeof(existing) - 1);

        if (len < 0) {
            ds_warn("[Wayland][IME] readlink failed: /%s: %s",
                    destination, strerror(errno));
            return -1;
        }

        existing[len] = '\0';

        if (strcmp(existing, target) == 0) {
            ds_log("[Wayland][IME] link already present: /%s -> %s",
                   destination, target);
            return 0;
        }

        if (unlink(destination) < 0) {
            ds_warn("[Wayland][IME] unlink failed: /%s: %s",
                    destination, strerror(errno));
            return -1;
        }
    } else if (errno != ENOENT) {
        ds_warn("[Wayland][IME] cannot inspect /%s: %s",
                destination, strerror(errno));
        return -1;
    }

    /*
     * Do not stat(destination) before pivot_root():
     * its absolute symlink target belongs to the guest namespace.
     */
    if (symlink(target, destination) < 0) {
        ds_warn("[Wayland][IME] symlink failed: /%s -> %s: %s",
                destination, target, strerror(errno));
        return -1;
    }

    ds_log("[Wayland][IME] binary linked: /%s -> %s",
           destination, target);

    return 0;
}

static int ds_setup_ime_runtime(void)
{
    const char *buffer_mode = getenv("TRIERARCH_BUFFER");
    int use_shm = buffer_mode &&
                  strcmp(buffer_mode, "shm") == 0;

    if (use_shm) {
        if (ds_link_ime_binary(DS_IME_BRIDGE_NAME, 1) < 0) {
            ds_warn("[Wayland][IME] bridge link setup failed");
            return -1;
        }

        /*
         * CONTEXT NOTE:
         * Do not create IME runtime directories here.
         *
         * This function runs before pivot_root(), and systemd
         * may subsequently mount a new /run filesystem.
         *
         * The KWin systemd drop-in creates the directory
         * through ExecStartPre in the live guest namespace.
         */
        ds_log("[Wayland][IME] SHM bridge linked in /usr/local/bin");
        return 0;
    }

    /*
     * CONTEXT NOTE:
     * DMA-BUF uses only the optional device reporter.
     * Its IPC socket remains /run/wayland/dmabuf-feedback.sock.
     */
    if (ds_link_ime_binary(DS_DMABUF_REPORT_NAME, 0) < 0) {
        ds_warn("[Wayland][DMA-BUF] reporter link setup failed");
        return -1;
    }

    ds_log("[Wayland][DMA-BUF] reporter link setup completed");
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
        "/usr/local/bin/" DS_DMABUF_REPORT_NAME;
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
/* BEFORE
 * int ds_setup_wayland_socket(void) {
 */

/* AFTER
 * CONTEXT NOTE:
 * Called before pivot_root(), with cwd inside the guest rootfs.
 *
 * Plasma runs through systemd user services, not startplasma.
 * Persist XDG_MENU_PREFIX in the guest environment generator
 * and rebuild KService cache before plasmashell starts.
 */
static int ds_setup_plasma_menu(void)
{
    const char *env_dir = "etc/environment.d";
    const char *env_file = "etc/environment.d/90-droidspaces-plasma.conf";

    const char *unit_dir =
        "etc/systemd/user/plasma-plasmashell.service.d";

    const char *unit_file =
        "etc/systemd/user/plasma-plasmashell.service.d/"
        "90-droidspaces-menu.conf";

    if (mkdir_p(env_dir, 0755) < 0 ||
        mkdir_p(unit_dir, 0755) < 0) {
        ds_warn("[Wayland][Plasma] cannot create configuration: %s",
                strerror(errno));
        return -1;
    }

    FILE *file = fopen(env_file, "w");

    if (!file) {
        ds_warn("[Wayland][Plasma] cannot write %s: %s",
                env_file, strerror(errno));
        return -1;
    }

    int written = fprintf(file, "XDG_MENU_PREFIX=plasma-\n");
    int closed = fclose(file);

    if (written < 0 || closed != 0) {
        ds_warn("[Wayland][Plasma] environment write failed");
        return -1;
    }

    file = fopen(unit_file, "w");

    if (!file) {
        ds_warn("[Wayland][Plasma] cannot write %s: %s",
                unit_file, strerror(errno));
        return -1;
    }

    /*
     * CONTEXT NOTE:
     * Run in the actual Plasma user session so the cache is
     * generated for the correct UID and XDG environment.
     *
     * The '-' prefix allows plasmashell to start if the
     * cache rebuild is unavailable.
     */
    written = fprintf(file,
        "[Service]\n"
        "Environment=XDG_MENU_PREFIX=plasma-\n"
        "ExecStartPre=-/usr/bin/kbuildsycoca6 --noincremental\n");

    closed = fclose(file);

    if (written < 0 || closed != 0) {
        ds_warn("[Wayland][Plasma] service override write failed");
        return -1;
    }

    if (setenv("XDG_MENU_PREFIX", "plasma-", 1) < 0) {
        ds_warn("[Wayland][Plasma] setenv failed: %s",
                strerror(errno));
        return -1;
    }

    ds_log("[Wayland][Plasma] menu prefix configured; "
           "KService cache rebuild scheduled");

    return 0;
}
static int ds_cleanup_kwin_shm_dropin(void)
{
    const char *unit_file =
        "etc/systemd/user/plasma-kwin_wayland.service.d/"
        "10-droidspaces-wayland.conf";

    if (unlink(unit_file) == 0) {
        ds_log("[Wayland][DMA-BUF] removed SHM KWin drop-in: /%s",
               unit_file);
        return 0;
    }

    if (errno == ENOENT) {
        ds_log("[Wayland][DMA-BUF] SHM KWin drop-in already absent");
        return 0;
    }

    ds_warn("[Wayland][DMA-BUF] cannot remove KWin drop-in: /%s: %s",
            unit_file, strerror(errno));

    return -1;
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

  ds_load_renderer_environment();

  /*
   * CONTEXT NOTE:
   * Resolve the buffer mode before selecting the guest socket.
   * DMA-BUF remains the default when no mode is configured.
   */
  const char *buffer_mode = getenv("TRIERARCH_BUFFER");

  if (!buffer_mode || !*buffer_mode) {
      if (setenv("TRIERARCH_BUFFER", "dmabuf", 1) < 0) {
          ds_warn("[Wayland] failed to set default buffer mode: %s",
                  strerror(errno));
          return -1;
      }

      buffer_mode = getenv("TRIERARCH_BUFFER");
  }

  int use_shm = buffer_mode &&
                strcmp(buffer_mode, "shm") == 0;

  /*
   * SHM:
   *   Guest applications connect to nested KWin.
   *
   * DMA-BUF:
   *   Guest applications connect directly to Trierarch.
   */
  const char *guest_display = use_shm
      ? "wayland-0"
      : "/run/wayland/wayland-trierarch";

  if (setenv("WAYLAND_DISPLAY", guest_display, 1) < 0) {
      ds_warn("[Wayland] failed to set WAYLAND_DISPLAY: %s",
              strerror(errno));
      return -1;
  }

  ds_log("[Wayland] buffer=%s guest_display=%s",
         buffer_mode ? buffer_mode : "dmabuf",
         guest_display);

  if (ds_setup_virgl_runtime() < 0) {
      ds_warn("[Wayland][VirGL] host socket runtime setup failed");
      return -1;
  }

  if (ds_setup_ime_runtime() < 0) {
      ds_warn("[Wayland] runtime component setup failed");
  }

  if (ds_setup_plasma_menu() < 0) {
        ds_warn("[Wayland][Plasma] menu integration failed");
  }

  if (use_shm) {
      if (ds_setup_wayland_ime() < 0) {
          ds_warn("[Wayland][IME] KWin integration failed");
      }
  } else {
      if (ds_cleanup_kwin_shm_dropin() < 0) {
          ds_warn("[Wayland][DMA-BUF] KWin SHM cleanup failed");
          return -1;
      }
  }

  /*
   * CONTEXT NOTE:
   * DMA-BUF feedback socket is not required in SHM mode.
   */
  if (!use_shm) {
      if (ds_setup_dmabuf_feedback_socket() < 0) {
          ds_warn("[Wayland][DMA-BUF] feedback socket not exposed");
      }
  }
  ds_log("[Wayland] WAYLAND_DISPLAY=%s",
         getenv("WAYLAND_DISPLAY")
             ? getenv("WAYLAND_DISPLAY")
             : "(unset)");

  return 0;
}

void ds_wayland_env_save(FILE *f, struct ds_config *cfg) {
  if (!f || !cfg)
    return;

  if (!is_android() || !cfg->wayland ||
      cfg->x11 || cfg->anland)
    return;

  const char *buffer = getenv("TRIERARCH_BUFFER");

  if (buffer && strcmp(buffer, "shm") == 0) {
    fprintf(f, "export WAYLAND_DISPLAY='wayland-0'\n");
    fprintf(f, "export XDG_MENU_PREFIX='plasma-'\n");

    ds_log("[Wayland][ENV] SHM: guest display=wayland-0");
  } else {
    /* Default buffer mode: DMA-BUF. */
    fprintf(f,
            "export WAYLAND_DISPLAY="
            "'/run/wayland/wayland-trierarch'\n");

    ds_log("[Wayland][ENV] DMA-BUF: guest display="
           "/run/wayland/wayland-trierarch");
  }

  /* Common Wayland environment. */
  fprintf(f, "export QT_QPA_PLATFORM='wayland'\n");
  fprintf(f, "export XDG_SESSION_TYPE='wayland'\n");
  fprintf(f, "export KWIN_OPENGL_INTERFACE='egl'\n");
  fprintf(f, "export WLR_BACKENDS='wayland'\n");
}

