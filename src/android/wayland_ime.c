/*
 * Droidspaces v7 - Trierarch Wayland IME integration
 *
 * Install the KWin input method desktop entry, configuration
 * and nested Wayland systemd service override.
 *
 * Called before pivot_root(), with cwd inside the rootfs.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#define _GNU_SOURCE

#include "droidspaces.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ============================================================
 * Context: KWin IME integration paths.
 *
 * Relative paths refer to the container rootfs.
 * Absolute paths embedded in configuration refer to the
 * runtime filesystem after pivot_root().
 * ============================================================ */

#define IME_DESKTOP_PATH \
    "usr/share/applications/trierarch-wayland-ime.desktop"

#define IME_DROPIN_DIR \
    "etc/systemd/user/plasma-kwin_wayland.service.d"

#define IME_DROPIN_PATH \
    IME_DROPIN_DIR "/10-droidspaces-wayland.conf"

#define IME_SYSTEM_CONFIG \
    "etc/xdg/kwinrc"

#define IME_ROOT_CONFIG \
    "root/.config/kwinrc"

#define IME_RUNTIME_DIR \
    "run/wayland/ime"

#define IME_SOCKET \
    "/run/wayland/ime/trierarch-ime.sock"

#define IME_DESKTOP_ENTRY \
    "/usr/share/applications/trierarch-wayland-ime.desktop"

/* ============================================================
 * Context: desktop entry used by KWin to launch the provider.
 *
 * KWin must launch this process itself so that the input method
 * receives its authorized WAYLAND_SOCKET.
 * ============================================================ */

static const char ime_desktop_content[] =
    "[Desktop Entry]\n"
    "Type=Application\n"
    "Name=Trierarch Wayland Input Method\n"
    "GenericName=Input Method\n"
    "Comment=Forward Android keyboard text to the active Wayland text input\n"
    "Exec=/usr/bin/trierarch-wayland-ime-bridge --socket "
        IME_SOCKET "\n"
    "Terminal=false\n"
    "NoDisplay=true\n"
    "StartupNotify=false\n"
    "X-KDE-Wayland-VirtualKeyboard=true\n";

/* ============================================================
 * Context: standard Plasma user service.
 *
 * KWin connects upstream to Trierarch and exposes wayland-0
 * for applications running inside the Plasma session.
 *
 * Reset ExecStart before replacing the original command.
 * ============================================================ */

static const char ime_kwin_dropin[] =
    "[Service]\n"
    "Environment=WAYLAND_DISPLAY=wayland-0\n"
    "ExecStart=\n"
    "ExecStart=/usr/bin/kwin_wayland_wrapper "
        "--wayland-display /run/wayland/wayland-trierarch "
        "--socket wayland-0 --xwayland\n";

/* ============================================================
 * Context: create parent directories inside the rootfs.
 * ============================================================ */

static int ime_mkdir_p(const char *path)
{
    char buf[4096];

    if (strlen(path) >= sizeof(buf)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    strcpy(buf, path);

    for (char *p = buf; *p; ++p) {
        if (*p != '/')
            continue;

        *p = '\0';

        if (*buf && mkdir(buf, 0755) < 0 && errno != EEXIST)
            return -1;

        *p = '/';
    }

    if (mkdir(buf, 0755) < 0 && errno != EEXIST)
        return -1;

    return 0;
}

/* ============================================================
 * Context: atomic file replacement.
 *
 * Write into a temporary file in the same directory, then
 * rename it. Existing configuration is not truncated in place.
 * ============================================================ */

static int ime_write_atomic(const char *path,
                            const char *content,
                            size_t length,
                            mode_t mode)
{
    char tmp[4096];
    int fd;
    int saved_errno;
    size_t offset = 0;

    if (snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path)
        >= (int)sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    fd = mkstemp(tmp);
    if (fd < 0)
        return -1;

    if (fchmod(fd, mode) < 0)
        goto fail;

    while (offset < length) {
        ssize_t n = write(fd, content + offset, length - offset);

        if (n < 0 && errno == EINTR)
            continue;

        if (n <= 0) {
            if (n == 0)
                errno = EIO;
            goto fail;
        }

        offset += (size_t)n;
    }

    if (fsync(fd) < 0)
        goto fail;

    if (close(fd) < 0) {
        fd = -1;
        goto fail;
    }

    fd = -1;

    if (rename(tmp, path) < 0)
        goto fail;

    return 0;

fail:
    saved_errno = errno;

    if (fd >= 0)
        close(fd);

    unlink(tmp);
    errno = saved_errno;
    return -1;
}

/* ============================================================
 * Context: identify only the IME keys in [Wayland].
 *
 * Other KWin settings must remain untouched.
 * ============================================================ */

static int ime_is_key(const char *line)
{
    while (*line == ' ' || *line == '\t')
        ++line;

    return strncmp(line, "InputMethod=", 12) == 0 ||
           strncmp(line, "InputMethod[", 12) == 0 ||
           strncmp(line, "VirtualKeyboardEnabled=", 23) == 0 ||
           strncmp(line, "VirtualKeyboardEnabled[", 23) == 0;
}

/* ============================================================
 * Context: update KWin configuration.
 *
 * Preserve unrelated sections and keys.
 * Remove previous IME settings and insert the desired values
 * inside the existing [Wayland] section.
 * ============================================================ */

static int ime_update_kwin_config(const char *path)
{
    FILE *in = NULL;
    FILE *out = NULL;
    char *line = NULL;
    char *result = NULL;
    size_t capacity = 0;
    size_t result_size = 0;
    ssize_t n;
    int in_wayland = 0;
    int found_wayland = 0;
    int inserted = 0;
    int ret = -1;

    static const char settings[] =
        "InputMethod[$e]=" IME_DESKTOP_ENTRY "\n"
        "VirtualKeyboardEnabled=true\n";

    in = fopen(path, "r");

    if (!in && errno != ENOENT)
        goto done;

    out = open_memstream(&result, &result_size);
    if (!out)
        goto done;

    if (in) {
        while ((n = getline(&line, &capacity, in)) >= 0) {
            const char *p = line;

            while (*p == ' ' || *p == '\t')
                ++p;

            if (*p == '[') {
                /*
                 * Insert settings before leaving the first
                 * [Wayland] group.
                 */
                if (in_wayland && !inserted) {
                    if (fputs(settings, out) == EOF)
                        goto done;
                    inserted = 1;
                }

                in_wayland =
                    strncmp(p, "[Wayland]", 9) == 0;

                if (in_wayland)
                    found_wayland = 1;
            }

            if (in_wayland && ime_is_key(p))
                continue;

            if (fwrite(line, 1, (size_t)n, out) != (size_t)n)
                goto done;
        }

        if (ferror(in))
            goto done;
    }

    if (!inserted) {
        /*
         * Ensure the last existing line is terminated.
         */
        if (result_size && result[result_size - 1] != '\n') {
            if (fputc('\n', out) == EOF)
                goto done;
        }

        if (!found_wayland) {
            if (fputs("[Wayland]\n", out) == EOF)
                goto done;
        }

        if (fputs(settings, out) == EOF)
            goto done;
    }

    if (fclose(out) != 0) {
        out = NULL;
        goto done;
    }

    out = NULL;

    ret = ime_write_atomic(path, result, result_size, 0644);

done:
    if (in)
        fclose(in);

    if (out)
        fclose(out);

    free(line);
    free(result);

    return ret;
}

/* ============================================================
 * Public entry point.
 *
 * Call before pivot_root().
 * Binary staging remains handled by the existing
 * ds_setup_ime_runtime() in wayland.c.
 * ============================================================ */

int ds_setup_wayland_ime(void)
{
    if (ime_mkdir_p(IME_RUNTIME_DIR) < 0)
        goto fail;

    if (chmod(IME_RUNTIME_DIR, 0777) < 0)
        goto fail;

    if (ime_mkdir_p("usr/share/applications") < 0)
        goto fail;

    if (ime_mkdir_p(IME_DROPIN_DIR) < 0)
        goto fail;

    if (ime_mkdir_p("etc/xdg") < 0)
        goto fail;

    if (ime_mkdir_p("root/.config") < 0)
        goto fail;

    if (ime_write_atomic(IME_DESKTOP_PATH,
                         ime_desktop_content,
                         sizeof(ime_desktop_content) - 1,
                         0644) < 0)
        goto fail;

    if (ime_write_atomic(IME_DROPIN_PATH,
                         ime_kwin_dropin,
                         sizeof(ime_kwin_dropin) - 1,
                         0644) < 0)
        goto fail;

    if (ime_update_kwin_config(IME_SYSTEM_CONFIG) < 0)
        goto fail;

    if (ime_update_kwin_config(IME_ROOT_CONFIG) < 0)
        goto fail;

    ds_info("[Wayland][IME] KWin integration installed");

    return 0;

fail:
    ds_warn("[Wayland][IME] Integration setup failed: %s",
            strerror(errno));

    return -1;
}
