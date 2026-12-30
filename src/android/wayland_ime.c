/*
 * Droidspaces v7 - Wayland IME integration
 *
 * Install integration metadata into persistent rootfs paths.
 * Keep only the live IME socket under /run/wayland/ime.
 *
 * Called before pivot_root(), with cwd inside the guest rootfs.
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

/*
 * CONTEXT NOTE:
 * Paths without a leading slash are relative to the guest rootfs
 * before pivot_root().
 *
 * Runtime sockets must remain under /run.
 * Systemd configuration must not be installed under /run before boot.
 */

#define IME_INSTALL_DIR \
    "usr/local/share/droidspaces/ime"

#define IME_CONFIG_DIR \
    IME_INSTALL_DIR "/config"

#define IME_CONFIG_FILE \
    IME_CONFIG_DIR "/kwinrc"

#define IME_DESKTOP_FILE \
    "usr/share/applications/trierarch-wayland-ime.desktop"

#define IME_SYSTEMD_DIR \
    "etc/systemd/user"

#define IME_DROPIN_DIR \
    IME_SYSTEMD_DIR "/plasma-kwin_wayland.service.d"

#define IME_DROPIN_FILE \
    IME_DROPIN_DIR "/10-droidspaces-wayland.conf"

#define IME_WANTS_DIR \
    IME_SYSTEMD_DIR "/default.target.wants"

#define IME_BRIDGE \
    "/usr/local/bin/trierarch-wayland-ime-bridge"

#define IME_SOCKET \
    "/run/wayland/ime/trierarch-ime.sock"

#define IME_DESKTOP_ABS \
    "/" IME_DESKTOP_FILE

#define IME_KWIN_WRAPPER \
    "usr/bin/kwin_wayland_wrapper"

#define IME_KWIN_BINARY \
    "usr/bin/kwin_wayland"

static const char *const ime_user_unit_dirs[] = {
    "etc/systemd/user",
    "usr/lib/systemd/user",
    "usr/share/systemd/user",
    "lib/systemd/user",
};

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

static int ime_find_user_unit(const char *name,
                              char *absolute_path,
                              size_t path_size)
{
    for (size_t i = 0;
         i < sizeof(ime_user_unit_dirs) /
             sizeof(ime_user_unit_dirs[0]); ++i) {

        char candidate[4096];

        int n = snprintf(candidate, sizeof(candidate),
                         "%s/%s", ime_user_unit_dirs[i], name);

        if (n < 0 || (size_t)n >= sizeof(candidate))
            continue;

        if (access(candidate, F_OK) == 0) {
            n = snprintf(absolute_path, path_size,
                         "/%s", candidate);

            if (n < 0 || (size_t)n >= path_size) {
                errno = ENAMETOOLONG;
                return -1;
            }

            return 1;
        }
    }

    return 0;
}

/*
 * CONTEXT NOTE:
 * Enable the Plasma Wayland target through the persistent
 * system-wide user unit search path.
 *
 * Do not write into /run/user/<uid> before systemd starts.
 */
static int ime_enable_plasma_target(const char *target_path)
{
    char link_path[4096];
    char existing_target[4096];

    int n = snprintf(link_path, sizeof(link_path),
                     "%s/plasma-workspace-wayland.target",
                     IME_WANTS_DIR);

    if (n < 0 || (size_t)n >= sizeof(link_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    if (ime_mkdir_p(IME_WANTS_DIR) < 0)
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

    return symlink(target_path, link_path);
}

/*
 * CONTEXT NOTE:
 * Desktop entry is stored outside /run so KWin can resolve
 * the input method even after systemd mounts /run.
 */
static const char ime_desktop_content[] =
    "[Desktop Entry]\n"
    "Type=Application\n"
    "Name=Trierarch Wayland Input Method\n"
    "GenericName=Input Method\n"
    "Comment=Forward Android keyboard text to the active Wayland text input\n"
    "Exec=/usr/bin/env "
        "TRIERARCH_IME_LOG=/run/wayland/ime/trierarch-ime.log "
        IME_BRIDGE " --socket " IME_SOCKET "\n"
    "Terminal=false\n"
    "NoDisplay=true\n"
    "StartupNotify=false\n"
    "X-KDE-Wayland-VirtualKeyboard=true\n";

/*
 * CONTEXT NOTE:
 * ExecStartPre runs inside the live guest environment.
 * This is the correct time to create the runtime socket directory.
 *
 * The persistent configuration directory is added to
 * XDG_CONFIG_DIRS without replacing the user's XDG_CONFIG_HOME.
 */
static const char ime_kwin_dropin[] =
    "[Service]\n"

    /*
     * CONTEXT NOTE:
     * This environment belongs to the KWin user service.
     *
     * KWin connects to the Android Trierarch compositor.
     * Guest applications connect to KWin's wayland-0 socket.
     *
     * Do not use WAYLAND_DISPLAY=wayland-0 for the parent
     * compositor connection.
     */
    "Environment=WAYLAND_DISPLAY=/run/wayland/wayland-trierarch\n"
    "Environment=QT_QPA_PLATFORM=wayland\n"
    "Environment=XDG_SESSION_TYPE=wayland\n"
    "Environment=KWIN_OPENGL_INTERFACE=egl\n"
    "Environment=WLR_BACKENDS=wayland\n"

    /*
     * Keep the dedicated IME configuration outside /run.
     * The live socket directory is created during service startup.
     */
    "Environment=XDG_CONFIG_DIRS="
        "/usr/local/share/droidspaces/ime/config:/etc/xdg\n"

    "ExecStartPre=/usr/bin/mkdir -p /run/wayland/ime\n"
    "ExecStartPre=/usr/bin/chmod 0777 /run/wayland/ime\n"

    "ExecStart=\n"
    "ExecStart=/usr/bin/kwin_wayland_wrapper "
        "--wayland-display /run/wayland/wayland-trierarch "
        "--socket wayland-0\n";

/*
 * Dedicated KWin configuration.
 *
 * KWin reads this through XDG_CONFIG_DIRS.
 * Existing user kwinrc is not overwritten.
 */
static const char ime_kwin_config[] =
    "[Wayland]\n"
    "InputMethod=" IME_DESKTOP_ABS "\n"
    "VirtualKeyboardEnabled=true\n";

int ds_setup_wayland_ime(void)
{
    const char *buffer_mode = getenv("TRIERARCH_BUFFER");

    /*
     * CONTEXT NOTE:
     * Nested KWin IME integration is enabled only for SHM.
     */
    if (!buffer_mode || strcmp(buffer_mode, "shm") != 0) {
        ds_log("[Wayland][IME] skipped: buffer mode is not SHM");
        return 0;
    }

    char kwin_unit[4096];
    char plasma_target[4096];

    ds_log("[Wayland][IME] preparing persistent KWin integration");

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

    if (ime_mkdir_p(IME_CONFIG_DIR) < 0)
        goto fail;

    if (ime_mkdir_p(IME_DROPIN_DIR) < 0)
        goto fail;

    if (ime_mkdir_p("usr/share/applications") < 0)
        goto fail;

    if (ime_write_atomic(
            IME_DESKTOP_FILE,
            ime_desktop_content,
            sizeof(ime_desktop_content) - 1,
            0644) < 0)
        goto fail;

    if (ime_write_atomic(
            IME_CONFIG_FILE,
            ime_kwin_config,
            sizeof(ime_kwin_config) - 1,
            0644) < 0)
        goto fail;

    if (ime_write_atomic(
            IME_DROPIN_FILE,
            ime_kwin_dropin,
            sizeof(ime_kwin_dropin) - 1,
            0644) < 0)
        goto fail;

    if (ime_enable_plasma_target(plasma_target) < 0)
        goto fail;

    ds_log("[Wayland][IME] KWin service: %s", kwin_unit);

    ds_log("[Wayland][IME] persistent drop-in: /%s",
           IME_DROPIN_FILE);

    ds_log("[Wayland][IME] persistent config: /%s",
           IME_CONFIG_FILE);

    ds_log("[Wayland][IME] desktop entry: /%s",
           IME_DESKTOP_FILE);

    ds_log("[Wayland][IME] Plasma target enabled: /%s",
           IME_WANTS_DIR);

    ds_log("[Wayland][IME] SHM integration prepared");

    return 0;

fail:
    ds_warn("[Wayland][IME] persistent integration setup failed: %s",
            strerror(errno));

    return -1;
}
