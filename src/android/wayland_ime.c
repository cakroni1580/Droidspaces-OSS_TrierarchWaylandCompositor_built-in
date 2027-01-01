/*
 * BEFORE:
 * IME hanya aktif untuk SHM.
 * KWin menggunakan drop-in khusus dan XDG_CONFIG_DIRS.
 * Plasma target diaktifkan otomatis.
 *
 * AFTER:
 * IME tersedia untuk SHM dan DMA-BUF.
 * Default IME menggunakan system-wide kwinrc.
 * Session selector mengelola pemilihan desktop.
 *
 * CONTEXT NOTE:
 * Dipanggil sebelum pivot_root().
 * Tidak membuat service KWin tambahan.
 * Tidak mengaktifkan Plasma secara otomatis.
 * Tidak menjalankan bridge secara manual.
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

#define IME_DESKTOP_FILE \
    "usr/share/applications/trierarch-wayland-ime.desktop"

#define IME_DESKTOP_ABS \
    "/" IME_DESKTOP_FILE

#define IME_BRIDGE \
    "/usr/local/bin/trierarch-wayland-ime-bridge"

#define IME_SOCKET \
    "/run/wayland/ime/trierarch-ime.sock"

#define IME_CONFIG_DIR \
    "etc/xdg"

#define IME_CONFIG_FILE \
    IME_CONFIG_DIR "/kwinrc"

#define IME_LEGACY_DROPIN \
    "etc/systemd/user/plasma-kwin_wayland.service.d/" \
    "10-droidspaces-wayland.conf"

#define IME_LEGACY_CONFIG \
    "usr/local/share/droidspaces/ime/config/kwinrc"

#define IME_LEGACY_TARGET \
    "etc/systemd/user/default.target.wants/" \
    "plasma-workspace-wayland.target"

/*
 * CONTEXT NOTE:
 * Desktop entry harus terlihat di KDE Virtual Keyboard.
 *
 * KWin tetap menjadi pemilik lifecycle bridge.
 * Environment khusus bridge diteruskan melalui Exec=.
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
    "NoDisplay=false\n"
    "StartupNotify=false\n"
    "X-KDE-Wayland-VirtualKeyboard=true\n";

/*
 * CONTEXT NOTE:
 * Konfigurasi default sistem.
 * Konfigurasi user ~/.config/kwinrc tetap memiliki prioritas.
 */
static const char ime_kwin_config[] =
    "\n"
    "# BEGIN DROIDSPACES DEFAULT IME\n"
    "[Wayland]\n"
    "InputMethod=" IME_DESKTOP_ABS "\n"
    "VirtualKeyboardEnabled=true\n"
    "# END DROIDSPACES DEFAULT IME\n";

static int ime_write_atomic(const char *path,
                            const char *content,
                            size_t length,
                            mode_t mode)
{
    char tmp[4096];

    int n = snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);

    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    int fd = mkstemp(tmp);

    if (fd < 0)
        return -1;

    int saved_errno;
    size_t offset = 0;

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

/*
 * CONTEXT NOTE:
 * Hanya menghapus konfigurasi legacy milik Droidspaces.
 * Tidak menghapus direktori drop-in atau konfigurasi lain.
 */
static int ime_remove_legacy_file(const char *path)
{
    if (unlink(path) == 0) {
        ds_log("[Wayland][IME] removed legacy file: /%s",
               path);
        return 0;
    }

    if (errno == ENOENT)
        return 0;

    ds_warn("[Wayland][IME] cannot remove /%s: %s",
            path, strerror(errno));

    return -1;
}

/*
 * CONTEXT NOTE:
 * Pertahankan konfigurasi kwinrc sistem yang sudah ada.
 * Tambahkan default IME satu kali, tanpa menimpa file.
 *
 * KConfig menggabungkan group [Wayland] yang berulang.
 */
static int ime_install_kwin_default(void)
{
    FILE *file = fopen(IME_CONFIG_FILE, "r");

    if (!file && errno != ENOENT)
        return -1;

    if (file) {
        char line[1024];

        while (fgets(line, sizeof(line), file)) {
            if (strcmp(line,
                       "# BEGIN DROIDSPACES DEFAULT IME\n") == 0) {
                fclose(file);
                return 0;
            }
        }

        if (ferror(file)) {
            fclose(file);
            return -1;
        }

        fclose(file);
    }

    file = fopen(IME_CONFIG_FILE, "a");

    if (!file)
        return -1;

    int written = fputs(ime_kwin_config, file);
    int closed = fclose(file);

    if (written == EOF || closed != 0)
        return -1;

    ds_log("[Wayland][IME] system-wide KWin default installed");

    return 0;
}

int ds_setup_wayland_ime(void)
{
    ds_log("[Wayland][IME] preparing universal IME integration");

    /*
     * BEFORE:
     * Hanya SHM yang memasang integrasi IME.
     *
     * AFTER:
     * Tidak ada pemeriksaan TRIERARCH_BUFFER.
     *
     * CONTEXT NOTE:
     * Kedua buffer mode menggunakan provider IME yang sama.
     */

    if (mkdir_p("usr/share/applications", 0755) < 0 ||
        mkdir_p(IME_CONFIG_DIR, 0755) < 0 ||
        mkdir_p("run/wayland/ime", 01777) < 0)
        goto fail;

    /*
     * mkdir_p() dapat dipengaruhi umask.
     * Pastikan user desktop memiliki akses menulis.
     */
    if (chmod("run/wayland/ime", 01777) < 0)
        goto fail;

    ds_log("[Wayland][IME] runtime directory prepared: "
           "/run/wayland/ime");
    if (ime_write_atomic(
            IME_DESKTOP_FILE,
            ime_desktop_content,
            sizeof(ime_desktop_content) - 1,
            0644) < 0)
        goto fail;

    if (ime_install_kwin_default() < 0)
        goto fail;

    /*
     * CONTEXT NOTE:
     * Bersihkan integrasi SHM lama.
     *
     * Tidak ada lagi:
     * - override ExecStart KWin
     * - XDG_CONFIG_DIRS khusus IME
     * - automatic Plasma target
     */
    if (ime_remove_legacy_file(IME_LEGACY_DROPIN) < 0 ||
        ime_remove_legacy_file(IME_LEGACY_CONFIG) < 0 ||
        ime_remove_legacy_file(IME_LEGACY_TARGET) < 0)
        goto fail;

    ds_log("[Wayland][IME] desktop entry: /%s",
           IME_DESKTOP_FILE);

    ds_log("[Wayland][IME] default configuration: /%s",
           IME_CONFIG_FILE);

    ds_log("[Wayland][IME] enabled for SHM and DMA-BUF");

    return 0;

fail:
    ds_warn("[Wayland][IME] universal integration failed: %s",
            strerror(errno));

    return -1;
}
