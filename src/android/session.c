/*
 * Droidspaces v7 - Universal Wayland session selector
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * - Interactive Bash menampilkan pilihan Wayland session.
 * - Launcher menggunakan systemd --user.
 * - Mendukung login shell dan non-login shell.
 * - Terminal tetap berada di shell setelah session dipilih.
 *
 * CONTEXT NOTE:
 * - Dipanggil sebelum pivot_root().
 * - Current working directory adalah rootfs guest.
 * - Desktop dijalankan oleh user manager, bukan runtime C.
 * - Tidak mengubah renderer, buffer, atau konfigurasi KWin.
 * - Session berasal dari /usr/share/wayland-sessions/.
 */

#define _GNU_SOURCE

#include "droidspaces.h"
#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

#define DS_SESSION_SCRIPT \
    "usr/local/bin/droidspaces-session"

#define DS_SESSION_BASHRC \
    "etc/bash.bashrc"

#define DS_SESSION_PROFILE \
    "etc/profile"

#define DS_SESSION_MARKER \
    "# BEGIN DROIDSPACES SESSION SELECTOR"

#define DS_SESSION_END_MARKER \
    "# END DROIDSPACES SESSION SELECTOR"

/*
 * CONTEXT NOTE:
 * Menghapus hanya hook session selector milik Droidspaces.
 * Isi lain bash.bashrc/profile harus tetap dipertahankan.
 * Dipanggil ketika buffer mode SHM.
 */
static int ds_remove_session_hook(const char *path)
{
    FILE *input;
    FILE *output;
    struct stat st;
    char line[512];
    char temporary[PATH_MAX];
    int inside_block = 0;
    int changed = 0;

    input = fopen(path, "r");

    if (!input) {
        if (errno == ENOENT)
            return 0;

        ds_warn("[Session] Cannot read /%s: %s",
                path, strerror(errno));
        return -1;
    }

    if (fstat(fileno(input), &st) < 0) {
        ds_warn("[Session] Cannot stat /%s: %s",
                path, strerror(errno));
        fclose(input);
        return -1;
    }

    int n = snprintf(temporary, sizeof(temporary),
                     "%s.tmp.XXXXXX", path);

    if (n < 0 || (size_t)n >= sizeof(temporary)) {
        fclose(input);
        errno = ENAMETOOLONG;
        return -1;
    }

    int fd = mkstemp(temporary);

    if (fd < 0) {
        ds_warn("[Session] Cannot create temporary file for /%s: %s",
                path, strerror(errno));
        fclose(input);
        return -1;
    }

    if (fchmod(fd, st.st_mode & 07777) < 0) {
        close(fd);
        unlink(temporary);
        fclose(input);
        return -1;
    }

    output = fdopen(fd, "w");

    if (!output) {
        close(fd);
        unlink(temporary);
        fclose(input);
        return -1;
    }

    while (fgets(line, sizeof(line), input)) {
        if (!inside_block &&
            strstr(line, DS_SESSION_MARKER)) {
            inside_block = 1;
            changed = 1;
            continue;
        }

        if (inside_block) {
            if (strstr(line, DS_SESSION_END_MARKER))
                inside_block = 0;

            continue;
        }

        if (fputs(line, output) == EOF) {
            ds_warn("[Session] Cannot write temporary hook: %s",
                    strerror(errno));
            fclose(input);
            fclose(output);
            unlink(temporary);
            return -1;
        }
    }

    if (ferror(input)) {
        ds_warn("[Session] Cannot read /%s: %s",
                path, strerror(errno));
        fclose(input);
        fclose(output);
        unlink(temporary);
        return -1;
    }

    fclose(input);

    if (fclose(output) != 0) {
        unlink(temporary);
        return -1;
    }

    if (!changed) {
        unlink(temporary);
        return 0;
    }

    if (rename(temporary, path) < 0) {
        ds_warn("[Session] Cannot replace /%s: %s",
                path, strerror(errno));
        unlink(temporary);
        return -1;
    }

    ds_log("[Session] Removed selector hook: /%s", path);
    return 0;
}

/*
 * CONTEXT NOTE:
 * SHM tidak menggunakan universal session selector.
 * Membersihkan hook lama agar tidak muncul ketika berganti mode.
 */
int ds_cleanup_session(void)
{
    if (ds_remove_session_hook(DS_SESSION_BASHRC) < 0)
        return -1;

    if (ds_remove_session_hook(DS_SESSION_PROFILE) < 0)
        return -1;

    if (unlink(DS_SESSION_SCRIPT) == 0) {
        ds_log("[Session] Removed selector script: /%s",
               DS_SESSION_SCRIPT);
    } else if (errno != ENOENT) {
        ds_warn("[Session] Cannot remove selector script: %s",
                strerror(errno));
        return -1;
    }

    ds_log("[Session] Selector disabled for SHM");
    return 0;
}

/*
 * CONTEXT NOTE:
 * Script di-source dari interactive Bash.
 * Gunakan return, bukan exit atau exec.
 */
static const char ds_session_script[] =
"#!/bin/bash\n"
"\n"
"# Droidspaces universal Wayland session selector\n"
"# CONTEXT: Launch desktop through systemd --user.\n"
"\n"
"[[ $- == *i* ]] || return 0\n"
"[[ -n \"${WAYLAND_DISPLAY:-}\" ]] || return 0\n"
"[[ -t 0 && -t 1 ]] || return 0\n"
"[[ -z \"${DS_SESSION_MENU_SHOWN:-}\" ]] || return 0\n"
"\n"
"# Prevent duplicate menus in nested shells.\n"
"export DS_SESSION_MENU_SHOWN=1\n"
"\n"
"if ! systemctl --user show-environment >/dev/null 2>&1; then\n"
"    echo '[Droidspaces] systemd user manager unavailable'\n"
"    return 0\n"
"fi\n"
"\n"
"# Do not launch another desktop while one is active.\n"
"if systemctl --user is-active --quiet \\\n"
"    droidspaces-desktop-session.service; then\n"
"    return 0\n"
"fi\n"
"\n"
"files=()\n"
"names=()\n"
"\n"
"# Read installed Wayland desktop entries.\n"
"for file in /usr/share/wayland-sessions/*.desktop; do\n"
"    [[ -f \"$file\" ]] || continue\n"
"\n"
"    name=$(sed -n '/^\\[Desktop Entry\\]/,/^\\[/s/^Name=//p' \\\n"
"        \"$file\" | head -n 1)\n"
"\n"
"    [[ -n \"$name\" ]] || name=${file##*/}\n"
"\n"
"    files+=(\"$file\")\n"
"    names+=(\"$name\")\n"
"done\n"
"\n"
"(( ${#files[@]} > 0 )) || return 0\n"
"\n"
"echo\n"
"echo '========================================'\n"
"echo '       Droidspaces Wayland Session'\n"
"echo '========================================'\n"
"\n"
"for ((i=0; i<${#files[@]}; i++)); do\n"
"    printf '  %d) %s\\n' \"$((i+1))\" \"${names[i]}\"\n"
"done\n"
"\n"
"echo '  0) Shell only'\n"
"echo\n"
"\n"
"read -r -p 'Select session: ' choice || return 0\n"
"\n"
"[[ \"$choice\" == 0 ]] && return 0\n"
"\n"
"if ! [[ \"$choice\" =~ ^[1-9][0-9]*$ ]] || \\\n"
"   (( ${#choice} > 5 )); then\n"
"    echo '[Droidspaces] Invalid selection'\n"
"    return 0\n"
"fi\n"
"\n"
"index=$((10#$choice - 1))\n"
"\n"
"if (( index >= ${#files[@]} )); then\n"
"    echo '[Droidspaces] Invalid selection'\n"
"    return 0\n"
"fi\n"
"\n"
/*
 * Ambil Exec= dari desktop entry dan jalankan langsung
 * melalui systemd --user.
 *
 * CONTEXT NOTE:
 * Parser ini ditujukan untuk Exec sederhana yang digunakan
 * Weston, Labwc, dan Plasma. Bukan parser desktop-entry penuh.
 * Tidak menggunakan eval atau shell -c.
 */
"exec_line=$(sed -n '/^\\[Desktop Entry\\]/,/^\\[/s/^Exec=//p' \\\n"
"    \"${files[index]}\" | head -n 1)\n"
"\n"
"if [[ -z \"$exec_line\" ]]; then\n"
"    echo '[Droidspaces] Session Exec entry is empty'\n"
"    return 0\n"
"fi\n"
"\n"
"# Split simple Exec command into executable and arguments.\n"
"read -r -a exec_args <<< \"$exec_line\"\n"
"\n"
"if (( ${#exec_args[@]} == 0 )); then\n"
"    echo '[Droidspaces] Invalid session command'\n"
"    return 0\n"
"fi\n"
"\n"
"echo \"[Droidspaces] Starting ${names[index]}\"\n"
"echo \"[Droidspaces] Exec: $exec_line\"\n"
"\n"
"# CONTEXT: Forward Wayland and renderer environment.\n"
"systemctl --user import-environment \\\n"
"    WAYLAND_DISPLAY XDG_SESSION_TYPE QT_QPA_PLATFORM \\\n"
"    TRIERARCH_RENDERER TRIERARCH_BUFFER \\\n"
"    GALLIUM_DRIVER TURNIP_KMD FD_FORCE_KGSL \\\n"
"    >/dev/null 2>&1\n"
"\n"
"# Clear an old inactive transient unit if present.\n"
"systemctl --user reset-failed \\\n"
"    droidspaces-desktop-session.service \\\n"
"    >/dev/null 2>&1 || true\n"
"\n"
"if systemd-run --user \\\n"
"    --unit=droidspaces-desktop-session \\\n"
"    --property=Type=exec \\\n"
"    -- \"${exec_args[@]}\"; then\n"
"    echo '[Droidspaces] Session launched'\n"
"else\n"
"    echo '[Droidspaces] Session launch failed'\n"
"fi\n"
"\n"
"echo '[Droidspaces] Returning to shell'\n"
"return 0\n";

/*
 * CONTEXT NOTE:
 * /etc/bash.bashrc digunakan interactive non-login Bash.
 * /etc/profile digunakan login shell.
 *
 * DS_SESSION_MENU_SHOWN mencegah menu muncul dua kali.
 */
static int ds_install_session_hook(const char *path)
{
    FILE *file;
    char line[512];
    int installed = 0;

    file = fopen(path, "r");

    if (file) {
        while (fgets(line, sizeof(line), file)) {
            if (strstr(line, DS_SESSION_MARKER)) {
                installed = 1;
                break;
            }
        }

        fclose(file);
    } else if (errno != ENOENT) {
        ds_warn("[Session] Cannot read /%s: %s",
                path, strerror(errno));
        return -1;
    }

    if (installed)
        return 0;

    file = fopen(path, "a");

    if (!file) {
        ds_warn("[Session] Cannot update /%s: %s",
                path, strerror(errno));
        return -1;
    }

    /*
     * Hook dapat dipasang pada bash.bashrc dan profile.
     *
     * CONTEXT:
     * Jangan menggantikan shell menggunakan exec.
     */
    int written = fputs(
        "\n"
        "# BEGIN DROIDSPACES SESSION SELECTOR\n"
        "if [ -n \"${BASH_VERSION:-}\" ]; then\n"
        "    if [[ $- == *i* ]] && "
        "[[ -n \"${WAYLAND_DISPLAY:-}\" ]] && "
        "[[ -r /usr/local/bin/droidspaces-session ]]; then\n"
        "        . /usr/local/bin/droidspaces-session\n"
        "    fi\n"
        "fi\n"
        "# END DROIDSPACES SESSION SELECTOR\n",
        file
    );

    int closed = fclose(file);

    if (written == EOF || closed != 0) {
        ds_warn("[Session] Failed writing /%s", path);
        return -1;
    }

    ds_log("[Session] Installed hook: /%s", path);

    return 0;
}

/*
 * Install session selector into persistent guest rootfs.
 *
 * CONTEXT NOTE:
 * Called before pivot_root(), with cwd inside guest rootfs.
 */
int ds_setup_session(void)
{
    FILE *file;

    if (mkdir_p("usr/local/bin", 0755) < 0) {
        ds_warn("[Session] mkdir failed: %s",
                strerror(errno));
        return -1;
    }

    file = fopen(DS_SESSION_SCRIPT, "w");

    if (!file) {
        ds_warn("[Session] Cannot write /%s: %s",
                DS_SESSION_SCRIPT, strerror(errno));
        return -1;
    }

    int written = fputs(ds_session_script, file);
    int closed = fclose(file);

    if (written == EOF || closed != 0) {
        ds_warn("[Session] Failed writing selector");
        return -1;
    }

    if (chmod(DS_SESSION_SCRIPT, 0755) < 0) {
        ds_warn("[Session] chmod failed: %s",
                strerror(errno));
        return -1;
    }

    /*
     * Login dan non-login Bash didukung.
     */
    if (ds_install_session_hook(DS_SESSION_BASHRC) < 0)
        return -1;

    if (ds_install_session_hook(DS_SESSION_PROFILE) < 0)
        return -1;

    ds_log("[Session] Universal Wayland selector installed");
    ds_log("[Session] Launcher: /%s", DS_SESSION_SCRIPT);
    ds_log("[Session] Bash hooks: /%s, /%s",
           DS_SESSION_BASHRC, DS_SESSION_PROFILE);

    return 0;
}
