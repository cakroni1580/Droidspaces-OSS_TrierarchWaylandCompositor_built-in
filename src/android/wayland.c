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
 * BEFORE:
 * XML dibaca beberapa kali dan raw XML disimpan dalam static cache.
 *
 * AFTER:
 * Satu parser untuk seluruh renderer preference.
 * XML hanya dibaca dari Android host sebelum pivot_root().
 *
 * CONTEXT NOTE:
 * buffer_mode adalah preference utama.
 * TRIERARCH_BUFFER di renderer_environment tidak boleh override.
 */

#define DS_RENDERER_PREFS_XML \
    "/data/data/com.droidspaces.app/shared_prefs/wayland_runtime_settings.xml"

#define DS_RENDERER_XML_MAX (64 * 1024)
#define DS_RENDERER_ENV_MAX 8192

struct ds_renderer_config {
    char buffer[16];
    char renderer[64];
    char environment[DS_RENDERER_ENV_MAX];
};

static const char *const ds_renderer_keys[] = {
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

static int ds_renderer_key_allowed(const char *key)
{
    for (size_t i = 0;
         i < sizeof(ds_renderer_keys) / sizeof(ds_renderer_keys[0]);
         ++i) {
        if (strcmp(key, ds_renderer_keys[i]) == 0)
            return 1;
    }

    return 0;
}

static char *ds_trim(char *str)
{
    while (*str && isspace((unsigned char)*str))
        ++str;

    char *end = str + strlen(str);

    while (end > str && isspace((unsigned char)end[-1]))
        --end;

    *end = '\0';
    return str;
}

/*
 * Decode XML entities exactly once.
 * Android SharedPreferences menggunakan &#10; untuk newline.
 */
static void ds_decode_xml_entities(char *str)
{
    static const struct {
        const char *entity;
        char value;
    } entities[] = {
        { "&#10;", '\n' },
        { "&#13;", '\r' },
        { "&#9;",  '\t' },
        { "&amp;", '&'  },
        { "&lt;",  '<'  },
        { "&gt;",  '>'  },
        { "&quot;", '"' },
        { "&apos;", '\'' },
    };

    char *src = str;
    char *dst = str;

    while (*src) {
        size_t i;

        for (i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i) {
            size_t len = strlen(entities[i].entity);

            if (strncmp(src, entities[i].entity, len) == 0) {
                *dst++ = entities[i].value;
                src += len;
                break;
            }
        }

        if (i == sizeof(entities) / sizeof(entities[0]))
            *dst++ = *src++;
    }

    *dst = '\0';
}

/*
 * Extract satu string preference dari XML.
 * Tidak memodifikasi XML asli.
 */
static int ds_xml_get_string(
    const char *xml,
    const char *name,
    char *out,
    size_t capacity)
{
    char tag[128];

    int n = snprintf(tag, sizeof(tag),
                     "<string name=\"%s\">", name);

    if (n < 0 || (size_t)n >= sizeof(tag))
        return -1;

    const char *start = strstr(xml, tag);

    if (!start)
        return 0;

    start += strlen(tag);

    const char *end = strstr(start, "</string>");

    if (!end)
        return -1;

    size_t len = (size_t)(end - start);

    if (len >= capacity)
        return -1;

    memcpy(out, start, len);
    out[len] = '\0';

    ds_decode_xml_entities(out);
    return 1;
}

/*
 * CONTEXT NOTE:
 * Dipanggil hanya ketika Android host filesystem masih tersedia.
 * Tidak menyimpan raw XML dan tidak mengubah environment.
 */
static int ds_renderer_config_load(struct ds_renderer_config *cfg)
{
    if (!cfg)
        return -1;

    memset(cfg, 0, sizeof(*cfg));

    strcpy(cfg->buffer, "dmabuf");
    strcpy(cfg->renderer, "auto");

    FILE *file = fopen(DS_RENDERER_PREFS_XML, "r");

    if (!file)
        return -1;

    char *xml = malloc(DS_RENDERER_XML_MAX);

    if (!xml) {
        fclose(file);
        return -1;
    }

    size_t len = fread(xml, 1, DS_RENDERER_XML_MAX - 1, file);
    int failed = ferror(file) || fgetc(file) != EOF;

    fclose(file);

    if (failed) {
        free(xml);
        return -1;
    }

    xml[len] = '\0';

    char buffer[32] = {0};
    char renderer[64] = {0};

    int b = ds_xml_get_string(xml, "buffer_mode",
                              buffer, sizeof(buffer));

    int r = ds_xml_get_string(xml, "graphics_renderer",
                              renderer, sizeof(renderer));

    int e = ds_xml_get_string(xml, "renderer_environment",
                              cfg->environment,
                              sizeof(cfg->environment));

    free(xml);

    if (b < 0 || r < 0 || e < 0)
        return -1;

    char *mode = ds_trim(buffer);

    if (strcmp(mode, "shm") == 0 ||
        strcmp(mode, "dmabuf") == 0)
        strcpy(cfg->buffer, mode);

    char *selected = ds_trim(renderer);

    if (*selected)
        strcpy(cfg->renderer, selected);

    return 0;
}

/*
 * CONTEXT NOTE:
 * Hanya fungsi ini yang mengelola renderer environment.
 * Buffer mode selalu diterapkan terakhir.
 */
static int ds_renderer_config_apply(
    const struct ds_renderer_config *cfg)
{
    if (!cfg)
        return -1;

    for (size_t i = 0;
         i < sizeof(ds_renderer_keys) / sizeof(ds_renderer_keys[0]);
         ++i) {
        unsetenv(ds_renderer_keys[i]);
    }

    char environment[DS_RENDERER_ENV_MAX];

    memcpy(environment, cfg->environment, sizeof(environment));
    environment[sizeof(environment) - 1] = '\0';

    char *saveptr = NULL;

    for (char *line = strtok_r(environment, "\n", &saveptr);
         line;
         line = strtok_r(NULL, "\n", &saveptr)) {

        line = ds_trim(line);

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

        if (!ds_renderer_key_allowed(key))
            continue;

        if (strcmp(key, "TRIERARCH_BUFFER") == 0)
            continue;

        if (setenv(key, value, 1) < 0)
            return -1;
    }

    return setenv("TRIERARCH_BUFFER", cfg->buffer, 1);
}
/*
 * CONTEXT NOTE:
 * Path relatif digunakan sebelum pivot_root().
 * Path absolut digunakan setelah pivot_root().
 *
 * Syarat:
 * /run harus tetap menunjuk filesystem yang sama pada kedua tahap.
 * Jika /run dimount ulang oleh runtime, gunakan lokasi runtime
 * lain yang memang dipertahankan oleh lifecycle Droidspaces.
 */
#define DS_RENDERER_STATE_REL "run/droidspaces-renderer.env"
#define DS_RENDERER_STATE_ABS "/run/droidspaces-renderer.env"

static int ds_renderer_state_save(
    const struct ds_renderer_config *cfg)
{
    int fd = open(DS_RENDERER_STATE_REL,
                  O_WRONLY | O_CREAT | O_TRUNC |
                  O_NOFOLLOW | O_CLOEXEC, 0600);

    if (fd < 0)
        return -1;

    FILE *file = fdopen(fd, "w");

    if (!file) {
        close(fd);
        return -1;
    }

    /*
     * Simpan hanya variabel allowlist yang sudah diterapkan.
     * Tidak menyimpan XML atau seluruh environment proses.
     */
    for (size_t i = 0;
         i < sizeof(ds_renderer_keys) / sizeof(ds_renderer_keys[0]);
         ++i) {

        const char *key = ds_renderer_keys[i];
        const char *value = getenv(key);

        if (value && fprintf(file, "%s=%s\n", key, value) < 0) {
            fclose(file);
            return -1;
        }
    }

    (void)cfg;
    return fclose(file) == 0 ? 0 : -1;
}

static int ds_renderer_state_restore(void)
{
    int fd = open(DS_RENDERER_STATE_ABS,
                  O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

    if (fd < 0)
        return -1;

    FILE *file = fdopen(fd, "r");

    if (!file) {
        close(fd);
        return -1;
    }

    struct ds_renderer_config cfg = {0};

    strcpy(cfg.buffer, "dmabuf");

    size_t len = fread(cfg.environment, 1,
                       sizeof(cfg.environment) - 1, file);

    int failed = ferror(file) || fgetc(file) != EOF;

    fclose(file);

    if (failed)
        return -1;

    cfg.environment[len] = '\0';

    /*
     * Snapshot memakai format KEY=VALUE, bukan XML.
     * Ambil buffer mode sebelum renderer_config_apply()
     * mengabaikan TRIERARCH_BUFFER dari environment.
     */
    char copy[DS_RENDERER_ENV_MAX];

    memcpy(copy, cfg.environment, len + 1);

    char *saveptr = NULL;

    for (char *line = strtok_r(copy, "\n", &saveptr);
         line;
         line = strtok_r(NULL, "\n", &saveptr)) {

        if (strcmp(line, "TRIERARCH_BUFFER=shm") == 0)
            strcpy(cfg.buffer, "shm");

        if (strcmp(line, "TRIERARCH_BUFFER=dmabuf") == 0)
            strcpy(cfg.buffer, "dmabuf");
    }

    return ds_renderer_config_apply(&cfg);
}

static void ds_unmount_virgl_runtime(void)
{
    umount2(DS_VIRGL_VTEST_SOCKET_TARGET, MNT_DETACH);
    umount2(DS_VIRGL_RUNTIME_TARGET, MNT_DETACH);
}
static int ds_setup_virgl_runtime(
    const struct ds_renderer_config *cfg)
{
    /*
     * CONTEXT NOTE:
     * Runtime VirGL hanya dipasang ketika renderer=virgl.
     * Renderer lain tidak membutuhkan vtest socket.
     */
    ds_unmount_virgl_runtime();

    if (strcmp(cfg->renderer, "virgl") != 0)
        return 0;

    struct stat st;

    if (stat(DS_VIRGL_RUNTIME_SOURCE, &st) < 0 ||
        !S_ISDIR(st.st_mode))
        return -1;

    if (stat(DS_VIRGL_VTEST_SOCKET_SOURCE, &st) < 0 ||
        !S_ISSOCK(st.st_mode) ||
        (st.st_mode & 0777) != 0666)
        return -1;

    if (mkdir_p(DS_VIRGL_RUNTIME_TARGET, 0777) < 0)
        return -1;

    if (mount(DS_VIRGL_RUNTIME_SOURCE,
              DS_VIRGL_RUNTIME_TARGET,
              NULL, MS_BIND, NULL) < 0)
        return -1;

    if (ds_bind_mount_socket(
            DS_VIRGL_VTEST_SOCKET_SOURCE,
            DS_VIRGL_VTEST_SOCKET_TARGET,
            0, "VirGL vtest") < 0) {
        ds_unmount_virgl_runtime();
        return -1;
    }

    return 0;
}
static int ds_link_ime_binary(const char *name, int required)
{
    const char *bin_dir = "usr/local/bin";
    char source[PATH_MAX];
    char target[PATH_MAX];
    char destination[PATH_MAX];

    int n = snprintf(source, sizeof(source),
                     "%s/wayland/runtime/ime/%s",
                     DS_APP_SRC, name);
    if (n < 0 || (size_t)n >= sizeof(source)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    n = snprintf(target, sizeof(target),
                 "/usr/local/lib/droidspaces/ime/%s", name);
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
    const char *buffer = getenv("TRIERARCH_BUFFER");
    const char *src = DS_APP_SRC "/wayland/runtime/ime";
    const char *dst = "usr/local/lib/droidspaces/ime";
    struct stat st;

    if (!buffer)
        return -1;

    /*
     * CONTEXT NOTE:
     * Dipanggil sebelum pivot_root().
     * Bind mount di luar /run agar tetap tersedia
     * setelah systemd memasang ulang runtime filesystem.
     */
    if (stat(src, &st) < 0 || !S_ISDIR(st.st_mode)) {
        ds_warn("[Wayland][IME] runtime unavailable: %s", src);
        return -1;
    }

    if (chmod(src, 0755) < 0 ||
        mkdir_p(dst, 0755) < 0 ||
        mount(src, dst, NULL, MS_BIND, NULL) < 0) {
        ds_warn("[Wayland][IME] runtime bind failed: %s",
                strerror(errno));
        return -1;
    }

    ds_log("[Wayland][IME] runtime mounted: %s -> /%s",
           src, dst);

    if (strcmp(buffer, "shm") == 0)
        return ds_link_ime_binary(DS_IME_BRIDGE_NAME, 1);

    if (strcmp(buffer, "dmabuf") == 0)
        return ds_link_ime_binary(DS_DMABUF_REPORT_NAME, 0);

    return -1;
}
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
int ds_start_dmabuf_device_report(void) {
    const char *buffer_mode = getenv("TRIERARCH_BUFFER");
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
 * CONTEXT NOTE:
 * Persistent audio environment for Plasma shell.
 *
 * Android-side PipeWire is the only audio server.
 * Plasma connects through native PipeWire and PulseAudio
 * compatibility sockets exposed by pipewire.c.
 *
 * This configuration belongs to plasma-plasmashell.service,
 * not the PipeWire host lifecycle or KWin IME integration.
 */
static int ds_setup_plasma_pipewire(void)
{
    const char *unit_dir =
        "etc/systemd/user/plasma-plasmashell.service.d";

    const char *unit_file =
        "etc/systemd/user/plasma-plasmashell.service.d/"
        "20-droidspaces-pipewire.conf";

    if (mkdir_p(unit_dir, 0755) < 0) {
        ds_warn("[Wayland][Plasma][PipeWire] "
                "cannot create drop-in directory: %s",
                strerror(errno));
        return -1;
    }

    FILE *file = fopen(unit_file, "w");

    if (!file) {
        ds_warn("[Wayland][Plasma][PipeWire] "
                "cannot write drop-in: %s",
                strerror(errno));
        return -1;
    }

    int written = fprintf(file,
        "[Service]\n"

        /* Android-side PipeWire host */
        "Environment=PIPEWIRE_RUNTIME_DIR=/run/wayland/pipewire\n"
        "Environment=PIPEWIRE_REMOTE=pipewire-0\n"
        "Environment=PULSE_SERVER="
            "unix:/run/wayland/pipewire/pulse/native\n"

        /* Parent Trierarch compositor */
        "Environment=XDG_RUNTIME_DIR=/run/wayland\n"
        "Environment=WAYLAND_DISPLAY=wayland-trierarch\n"
        "Environment=QT_QPA_PLATFORM=wayland\n"
    );

    int closed = fclose(file);

    if (written < 0 || closed != 0) {
        ds_warn("[Wayland][Plasma][PipeWire] "
                "drop-in write failed");
        return -1;
    }

    ds_log("[Wayland][Plasma][PipeWire] "
           "persistent service environment configured");

    return 0;
}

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

  struct ds_renderer_config renderer;

  if (ds_renderer_config_load(&renderer) < 0)
      return -1;

  if (ds_renderer_config_apply(&renderer) < 0)
      return -1;

  if (ds_renderer_state_save(&renderer) < 0)
      return -1;

  int use_shm = strcmp(renderer.buffer, "shm") == 0;

  /*
   * SHM    : aplikasi guest -> nested KWin.
   * DMA-BUF: aplikasi guest -> Trierarch langsung.
   */
  const char *guest_display = use_shm
      ? "wayland-0"
      : "/run/wayland/wayland-trierarch";

  if (setenv("WAYLAND_DISPLAY", guest_display, 1) < 0)
      return -1;

  if (ds_setup_virgl_runtime(&renderer) < 0)
      return -1;

  if (ds_setup_ime_runtime() < 0)
      return -1;

  if (ds_setup_plasma_menu() < 0)
      return -1;
    
  if (ds_setup_plasma_pipewire() < 0)
      return -1;
    
  if (use_shm) {

      if (ds_cleanup_session() < 0) {
          ds_warn("[Wayland][SHM][Session] selector cleanup failed");
          return -1;
      }
      /*
       * SHM menggunakan KWin nested dan drop-in.
       */
      if (ds_setup_wayland_ime() < 0)
          return -1;
  } else {
      if (ds_setup_session() < 0) {
          ds_warn("[Wayland][DMA-BUF][Session] selector installation failed");
          return -1;
      }
      /*
       * DMA-BUF menggunakan KWin standard.
       * Tidak memasang drop-in nested KWin.
       */
      if (ds_cleanup_kwin_shm_dropin() < 0)
          return -1;

      if (ds_setup_dmabuf_feedback_socket() < 0)
          return -1;
  }
  if (ds_setup_pipewire_socket() < 0) {
      ds_warn("[Wayland][PipeWire] socket setup failed");
      return -1;
  }

  return 0;
}

void ds_wayland_env_restore(struct ds_config *cfg)
{
    if (!cfg ||
        !is_android() ||
        !cfg->wayland ||
        cfg->anland)
        return;

    ds_renderer_state_restore();
    ds_pipewire_env_restore();
}
/*
 * Simpan seluruh renderer environment yang masuk allowlist
 * ke /run/droidspaces.env melalui pemanggil ds_env_save().
 *
 * CONTEXT NOTE:
 * - Tidak membaca ulang SharedPreferences.
 * - Tidak membaca snapshot renderer.
 * - Menggunakan environment aktif setelah ds_env_boot_setup().
 * - Hanya mengekspor key dari ds_renderer_keys.
 * - Single quote di value di-escape agar aman untuk shell.
 * - SHM dan DMA-BUF tetap menggunakan display masing-masing.
 */

static int ds_wayland_write_shell_export(
    FILE *file,
    const char *key,
    const char *value)
{
    if (!file || !key || !value)
        return -1;

    if (fprintf(file, "export %s='", key) < 0)
        return -1;

    for (const char *p = value; *p; ++p) {
        if (*p == '\'') {
            if (fputs("'\\''", file) == EOF)
                return -1;
        } else {
            if (fputc(*p, file) == EOF)
                return -1;
        }
    }

    return fputs("'\n", file) == EOF ? -1 : 0;
}

void ds_wayland_env_save(FILE *f, struct ds_config *cfg)
{
    if (!f || !cfg ||
        !is_android() ||
        !cfg->wayland ||
        cfg->anland)
        return;

    /*
     * Context:
     * Persist renderer environment yang sudah aktif.
     * Jangan mengambil nilai langsung dari XML karena konfigurasi
     * runtime mungkin sudah melalui proses restore dan override.
     */
    for (size_t i = 0;
         i < sizeof(ds_renderer_keys) / sizeof(ds_renderer_keys[0]);
         ++i) {

        const char *key = ds_renderer_keys[i];
        const char *value = getenv(key);

        if (!value)
            continue;

        if (ds_wayland_write_shell_export(f, key, value) < 0) {
            ds_warn("[Wayland] failed to persist renderer variable: %s",
                    key);
            return;
        }
    }

    /*
     * SHM:
     * Guest aplikasi -> nested KWin.
     *
     * DMA-BUF:
     * Guest aplikasi -> Trierarch langsung.
     */
    const char *buffer = getenv("TRIERARCH_BUFFER");
    int use_shm = buffer && strcmp(buffer, "shm") == 0;

    const char *guest_display = use_shm
        ? "wayland-0"
        : "/run/wayland/wayland-trierarch";

    if (fprintf(f,
                "export WAYLAND_DISPLAY='%s'\n"
                "export QT_QPA_PLATFORM='wayland'\n"
                "export XDG_SESSION_TYPE='wayland'\n"
                "export KWIN_OPENGL_INTERFACE='egl'\n"
                "export WLR_BACKENDS='wayland'\n",
                guest_display) < 0) {
        ds_warn("[Wayland] failed to persist Wayland environment");
        return;
    }

    if (use_shm &&
        fprintf(f, "export XDG_MENU_PREFIX='plasma-'\n") < 0) {
        ds_warn("[Wayland][SHM] failed to persist Plasma menu prefix");
        return;
    }

    ds_pipewire_env_save(f);

    ds_log("[Wayland] renderer and display environment persisted "
           "(buffer=%s)", use_shm ? "shm" : "dmabuf");
}
