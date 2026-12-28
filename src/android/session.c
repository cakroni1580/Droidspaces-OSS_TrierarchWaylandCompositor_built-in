/*
 * Droidspaces v7 - Universal Wayland session selector
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * BEFORE:
 * Desktop session harus dijalankan manual dari terminal.
 *
 * AFTER:
 * Interactive Bash menampilkan pilihan Wayland session.
 * Launcher berjalan melalui systemd --user.
 * Terminal tetap berada di shell setelah session dipilih.
 *
 * CONTEXT NOTE:
 * - Dipanggil sebelum pivot_root().
 * - Current working directory adalah rootfs guest.
 * - Tidak menjalankan desktop dari proses C runtime.
 * - Tidak mengubah konfigurasi renderer atau KWin.
 * - Session diambil dari /usr/share/wayland-sessions/.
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

#define DS_SESSION_MARKER \
    "# BEGIN DROIDSPACES SESSION SELECTOR"

/*
 * Script dijalankan sebagai user yang membuka terminal.
 * Tidak melakukan fork dari proses runtime C.
 */
static const char ds_session_script[] =
"#!/bin/bash\n"
"\n"
"# Droidspaces universal Wayland session selector\n"
"# CONTEXT: Desktop launcher berjalan melalui systemd --user.\n"
"\n"
"[[ $- == *i* ]] || return 0\n"
"[[ -n \"${WAYLAND_DISPLAY:-}\" ]] || return 0\n"
"[[ -t 0 && -t 1 ]] || return 0\n"
"[[ -z \"${DS_SESSION_MENU_SHOWN:-}\" ]] || return 0\n"
"\n"
"# Hindari menu berulang pada subshell.\n"
"export DS_SESSION_MENU_SHOWN=1\n"
"\n"
"if ! systemctl --user show-environment >/dev/null 2>&1; then\n"
"    echo '[Droidspaces] systemd user manager unavailable'\n"
"    return 0\n"
"fi\n"
"\n"
"if systemctl --user is-active --quiet \\\n"
"    droidspaces-desktop-session.service; then\n"
"    return 0\n"
"fi\n"
"\n"
"files=()\n"
"names=()\n"
"\n"
"# Baca session yang terpasang dari paket desktop.\n"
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
"if (( index >= ${#files[@]} )); then\n"
"    echo '[Droidspaces] Invalid selection'\n"
"    return 0\n"
"fi\n"
"\n"
"if [[ ! -x /usr/bin/gio ]]; then\n"
"    echo '[Droidspaces] /usr/bin/gio is required'\n"
"    return 0\n"
"fi\n"
"\n"
"# Import environment yang tersedia ke user manager.\n"
"systemctl --user import-environment \\\n"
"    WAYLAND_DISPLAY XDG_SESSION_TYPE QT_QPA_PLATFORM \\\n"
"    TRIERARCH_RENDERER TRIERARCH_BUFFER \\\n"
"    GALLIUM_DRIVER TURNIP_KMD FD_FORCE_KGSL \\\n"
"    >/dev/null 2>&1\n"
"\n"
"echo \"[Droidspaces] Starting ${names[index]}\"\n"
"\n"
"# CONTEXT: GIO memproses Exec= dari desktop entry.\n"
"# Jangan eval Exec= sebagai shell command.\n"
"# RemainAfterExit menjaga penanda launcher sudah dipanggil.\n"
"systemd-run --user \\\n"
"    --unit=droidspaces-desktop-session \\\n"
"    --property=Type=exec \\\n"
"    --property=RemainAfterExit=yes \\\n"
"    /usr/bin/gio launch \"${files[index]}\"\n"
"\n"
"echo '[Droidspaces] Returning to shell'\n"
"return 0\n";


/*
 * Install script dan hook secara idempotent.
 *
 * CONTEXT NOTE:
 * Path relatif karena dipanggil sebelum pivot_root().
 */
int ds_setup_session(void)
{
    struct stat st;

    if (mkdir_p("usr/local/bin", 0755) < 0) {
        ds_warn("[Session] mkdir failed: %s", strerror(errno));
        return -1;
    }

    FILE *file = fopen(DS_SESSION_SCRIPT, "w");

    if (!file) {
        ds_warn("[Session] cannot write /%s: %s",
                DS_SESSION_SCRIPT, strerror(errno));
        return -1;
    }

    int written = fputs(ds_session_script, file);
    int closed = fclose(file);

    if (written == EOF || closed != 0)
        return -1;

    if (chmod(DS_SESSION_SCRIPT, 0755) < 0)
        return -1;

    /*
     * Debian interactive Bash membaca /etc/bash.bashrc.
     * Hook berlaku untuk root dan regular user.
     *
     * Jangan overwrite konfigurasi Bash yang sudah ada.
     */
    int installed = 0;

    file = fopen(DS_SESSION_BASHRC, "r");

    if (file) {
        char line[512];

        while (fgets(line, sizeof(line), file)) {
            if (strstr(line, DS_SESSION_MARKER)) {
                installed = 1;
                break;
            }
        }

        fclose(file);
    } else if (errno != ENOENT) {
        ds_warn("[Session] cannot read /%s: %s",
                DS_SESSION_BASHRC, strerror(errno));
        return -1;
    }

    if (!installed) {
        file = fopen(DS_SESSION_BASHRC, "a");

        if (!file) {
            ds_warn("[Session] cannot update /%s: %s",
                    DS_SESSION_BASHRC, strerror(errno));
            return -1;
        }

        /*
         * BEFORE:
         * Bash membuka shell tanpa session selector.
         *
         * AFTER:
         * Source selector agar return kembali ke shell.
         * Tidak menggunakan exec yang menggantikan Bash.
         */
        written = fputs(
            "\n"
            "# BEGIN DROIDSPACES SESSION SELECTOR\n"
            "if [[ $- == *i* ]] && "
            "[[ -n \"${WAYLAND_DISPLAY:-}\" ]] && "
            "[[ -r /usr/local/bin/droidspaces-session ]]; then\n"
            "    . /usr/local/bin/droidspaces-session\n"
            "fi\n"
            "# END DROIDSPACES SESSION SELECTOR\n",
            file
        );

        closed = fclose(file);

        if (written == EOF || closed != 0)
            return -1;
    }

    if (stat(DS_SESSION_SCRIPT, &st) < 0)
        return -1;

    ds_log("[Session] universal Wayland selector installed");
    ds_log("[Session] interactive Bash hook: /%s",
           DS_SESSION_BASHRC);

    return 0;
}
