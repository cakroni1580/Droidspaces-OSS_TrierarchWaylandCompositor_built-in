/*
 * Droidspaces v7 - Runtime-only Wayland IME integration
 *
 * SHM-only KWin input method integration.
 *
 * All generated files are stored in /run. No persistent rootfs
 * application entries, systemd drop-ins or KWin configuration
 * are installed by this integration.
 *
 * Called before pivot_root(), with cwd inside the rootfs.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#define _GNU_SOURCE

#include "droidspaces.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define IME_RUNTIME_DIR \
    "run/wayland/ime"

#define IME_RUNTIME_CONFIG \
    "run/wayland/ime/config/kwinrc"

#define IME_RUNTIME_DROPIN_DIR \
    "systemd/user/plasma-kwin_wayland.service.d"

#define IME_RUNTIME_DROPIN_NAME \
    "10-droidspaces-wayland.conf"

#define IME_RUNTIME_DESKTOP \
    "/run/wayland/ime/data/applications/trierarch-wayland-ime.desktop"

#define IME_RUNTIME_BRIDGE \
    "/run/wayland/ime/bin/trierarch-wayland-ime-bridge"

#define IME_SOCKET \
    "/run/wayland/ime/trierarch-ime.sock"

#define IME_KWIN_WRAPPER \
    "usr/bin/kwin_wayland_wrapper"

#define IME_KWIN_BINARY \
    "usr/bin/kwin_wayland"

static int ime_mkdir_p(const char *path);

static const char *const ime_user_unit_dirs[] = {
    "usr/lib/systemd/user",
    "usr/share/systemd/user",
    "lib/systemd/user",
};

/*
 * Resolve a user unit from the container's installed unit directories.
 * The returned path is absolute from the guest root.
 */
static int ime_find_user_unit(const char *name,
                              char *absolute_path,
                              size_t path_size)
{
    for (size_t i = 0;
         i < sizeof(ime_user_unit_dirs) / sizeof(ime_user_unit_dirs[0]);
         ++i) {
        char candidate[4096];

        int n = snprintf(candidate, sizeof(candidate),
                         "%s/%s", ime_user_unit_dirs[i], name);

        if (n < 0 || (size_t)n >= sizeof(candidate))
            continue;

        if (access(candidate, F_OK) == 0) {
            n = snprintf(absolute_path, path_size, "/%s", candidate);

            if (n < 0 || (size_t)n >= path_size) {
                errno = ENAMETOOLONG;
                return -1;
            }

            return 1;
        }
    }

    return 0;
}

static int ime_mkdir_p(const char *path)
{
    char buf[4096];

    if (!path || !*path || strlen(path) >= sizeof(buf)) {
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

    struct stat st;

    if (stat(buf, &st) < 0)
        return -1;

    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }

    return 0;
}

static int ime_write_atomic(const char *path,
                            const char *content,
                            size_t length,
                            mode_t mode)
{
    char tmp[4096];
    int fd;
    int saved_errno;
    size_t offset = 0;

    int n = snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);

    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    fd = mkstemp(tmp);

    if (fd < 0)
        return -1;

    if (fchmod(fd, mode) < 0)
        goto fail;

    while (offset < length) {
        ssize_t written = write(fd,
                                content + offset,
                                length - offset);

        if (written < 0 && errno == EINTR)
            continue;

        if (written <= 0) {
            if (written == 0)
                errno = EIO;
            goto fail;
        }

        offset += (size_t)written;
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

static int ime_is_key(const char *line)
{
    while (*line == ' ' || *line == '\t')
        ++line;

    return strncmp(line, "InputMethod=", 12) == 0 ||
           strncmp(line, "InputMethod[", 12) == 0 ||
           strncmp(line, "VirtualKeyboardEnabled=", 23) == 0 ||
           strncmp(line, "VirtualKeyboardEnabled[", 23) == 0;
}

/*
 * Generate the KWin configuration in the runtime filesystem.
 *
 * This intentionally does not read or modify /etc/xdg/kwinrc
 * or /root/.config/kwinrc.
 */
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
        "InputMethod[$e]=" IME_RUNTIME_DESKTOP "\n"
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
                if (in_wayland && !inserted) {
                    if (fputs(settings, out) == EOF)
                        goto done;

                    inserted = 1;
                }

                in_wayland = strncmp(p, "[Wayland]", 9) == 0;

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

    ret = ime_write_atomic(path,
                           result,
                           result_size,
                           0644);

done:
    if (in)
        fclose(in);

    if (out)
        fclose(out);

    free(line);
    free(result);

    return ret;
}

/*
 * Add the Plasma Wayland target to the runtime user manager.
 *
 * The link is placed under:
 * /run/user/<uid>/systemd/user/default.target.wants/
 *
 * This is deliberately not written into ~/.config/systemd/user.
 */
static int ime_enable_plasma_target(const char *target_path,
                                    const char *wants_dir)
{
    char link_path[4096];
    char existing_target[4096];

    int n = snprintf(link_path, sizeof(link_path),
                     "%s/plasma-workspace-wayland.target",
                     wants_dir);

    if (n < 0 || (size_t)n >= sizeof(link_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    if (ime_mkdir_p(wants_dir) < 0)
        return -1;

    struct stat st;

    if (lstat(link_path, &st) == 0) {
        if (!S_ISLNK(st.st_mode)) {
            errno = EEXIST;
            return -1;
        }

        ssize_t len = readlink(link_path,
                               existing_target,
                               sizeof(existing_target) - 1);

        if (len < 0)
            return -1;

        existing_target[len] = '\0';

        if (strcmp(existing_target, target_path) == 0)
            return 0;

        if (unlink(link_path) < 0)
            return -1;
    } else if (errno != ENOENT) {
        return -1;
    }

    if (symlink(target_path, link_path) < 0)
        return -1;

    return 0;
}

static const char ime_desktop_content[] =
    "[Desktop Entry]\n"
    "Type=Application\n"
    "Name=Trierarch Wayland Input Method\n"
    "GenericName=Input Method\n"
    "Comment=Forward Android keyboard text to the active Wayland text input\n"
    "Exec=" IME_RUNTIME_BRIDGE " --socket " IME_SOCKET "\n"
    "Terminal=false\n"
    "NoDisplay=true\n"
    "StartupNotify=false\n"
    "X-KDE-Wayland-VirtualKeyboard=true\n";

static const char ime_kwin_dropin[] =
    "[Service]\n"
    "Environment=WAYLAND_DISPLAY=wayland-0\n"
    "Environment=XDG_CONFIG_DIRS=/run/wayland/ime/config:/etc/xdg\n"
    "ExecStart=\n"
    "ExecStart=/usr/bin/kwin_wayland_wrapper "
        "--wayland-display /run/wayland/wayland-trierarch "
        "--socket wayland-0 --xwayland\n";

int ds_setup_wayland_ime(void)
{
    /*
     * CONTEXT NOTE:
     * Trierarch IME integration is supported only in SHM mode.
     * DMA-BUF must not create KWin configuration, user units,
     * desktop entries or IME runtime state.
     */
    const char *buffer_mode = getenv("TRIERARCH_BUFFER");

    if (!buffer_mode || strcmp(buffer_mode, "shm") != 0) {
        ds_log("[Wayland][IME] skipped: buffer mode is not SHM");
        return 0;
    }

    char kwin_unit[4096];
    char plasma_target[4096];

    char user_runtime[256];
    char user_systemd_dir[512];
    char user_dropin_dir[768];
    char user_wants_dir[768];
    char user_dropin_path[1024];

    unsigned long uid = (unsigned long)getuid();

    int n = snprintf(user_runtime, sizeof(user_runtime),
                     "run/user/%lu", uid);

    if (n < 0 || (size_t)n >= sizeof(user_runtime)) {
        errno = ENAMETOOLONG;
        goto fail;
    }

    n = snprintf(user_systemd_dir, sizeof(user_systemd_dir),
                 "%s/systemd/user", user_runtime);

    if (n < 0 || (size_t)n >= sizeof(user_systemd_dir)) {
        errno = ENAMETOOLONG;
        goto fail;
    }

    n = snprintf(user_dropin_dir, sizeof(user_dropin_dir),
                 "%s/%s",
                 user_systemd_dir,
                 IME_RUNTIME_DROPIN_DIR);

    if (n < 0 || (size_t)n >= sizeof(user_dropin_dir)) {
        errno = ENAMETOOLONG;
        goto fail;
    }

    n = snprintf(user_wants_dir, sizeof(user_wants_dir),
                 "%s/default.target.wants",
                 user_systemd_dir);

    if (n < 0 || (size_t)n >= sizeof(user_wants_dir)) {
        errno = ENAMETOOLONG;
        goto fail;
    }

    n = snprintf(user_dropin_path, sizeof(user_dropin_path),
                 "%s/%s",
                 user_dropin_dir,
                 IME_RUNTIME_DROPIN_NAME);

    if (n < 0 || (size_t)n >= sizeof(user_dropin_path)) {
        errno = ENAMETOOLONG;
        goto fail;
    }

    if (access(IME_KWIN_WRAPPER, X_OK) < 0 ||
        access(IME_KWIN_BINARY, X_OK) < 0) {
        ds_warn("[Wayland][IME] KWin is not installed; integration skipped");
        return 0;
    }

    int unit_found = ime_find_user_unit(
        "plasma-kwin_wayland.service",
        kwin_unit,
        sizeof(kwin_unit));

    if (unit_found <= 0) {
        ds_warn("[Wayland][IME] KWin user service not found; integration skipped");
        return 0;
    }

    int target_found = ime_find_user_unit(
        "plasma-workspace-wayland.target",
        plasma_target,
        sizeof(plasma_target));

    if (target_found <= 0) {
        ds_warn("[Wayland][IME] Plasma Wayland target not found; integration skipped");
        return 0;
    }

    /*
     * The runtime directory belongs to the guest /run filesystem.
     * The user manager's runtime path is created separately.
     */
    if (ime_mkdir_p(IME_RUNTIME_DIR) < 0)
        goto fail;

    if (chmod(IME_RUNTIME_DIR, 0777) < 0)
        goto fail;

    if (ime_mkdir_p("run/wayland/ime/data/applications") < 0)
        goto fail;

    if (ime_mkdir_p("run/wayland/ime/config") < 0)
        goto fail;

    if (ime_mkdir_p(user_runtime) < 0)
        goto fail;

    /*
     * CONTEXT NOTE:
     * systemd user manager expects its runtime directory to be
     * private to the corresponding UID.
     */
    if (chmod(user_runtime, 0700) < 0)
        goto fail;

    if (ime_mkdir_p(user_dropin_dir) < 0)
        goto fail;

    if (ime_write_atomic(
            "run/wayland/ime/data/applications/trierarch-wayland-ime.desktop",
            ime_desktop_content,
            sizeof(ime_desktop_content) - 1,
            0644) < 0)
        goto fail;

    if (ime_write_atomic(user_dropin_path,
                         ime_kwin_dropin,
                         sizeof(ime_kwin_dropin) - 1,
                         0644) < 0)
        goto fail;

    if (ime_update_kwin_config(IME_RUNTIME_CONFIG) < 0)
        goto fail;

    if (ime_enable_plasma_target(plasma_target,
                                 user_wants_dir) < 0)
        goto fail;

    ds_log("[Wayland][IME] KWin detected");
    ds_log("[Wayland][IME] KWin service: %s", kwin_unit);
    ds_log("[Wayland][IME] runtime drop-in: /%s", user_dropin_path);
    ds_log("[Wayland][IME] runtime config: /%s", IME_RUNTIME_CONFIG);
    ds_log("[Wayland][IME] runtime Plasma target enabled: /%s",
           user_wants_dir);
    ds_log("[Wayland][IME] SHM runtime integration prepared");

    return 0;

fail:
    ds_warn("[Wayland][IME] runtime integration setup failed: %s",
            strerror(errno));

    return -1;
}
