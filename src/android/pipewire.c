/*
 * - Dipanggil sebelum pivot_root().
 * - Binary dan lifecycle dikelola Java/Kotlin.
 * - Tidak melakukan spawn atau stop binary.
 * - Tidak memasang payload library Android ke guest.
 */

#define _GNU_SOURCE

#include "droidspaces.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <unistd.h>

#define DS_PW_RUNTIME_SOURCE \
    DS_APP_SRC "/pipewire-run"

#define DS_PW_RUNTIME_TARGET \
    "run/wayland/pipewire"

#define DS_PW_SOCKET_SOURCE \
    DS_PW_RUNTIME_SOURCE "/pipewire-0"

#define DS_PW_SOCKET_TARGET \
    DS_PW_RUNTIME_TARGET "/pipewire-0"

#define DS_PW_PULSE_SOURCE \
    DS_PW_RUNTIME_SOURCE "/pulse/native"

#define DS_PW_PULSE_TARGET \
    DS_PW_RUNTIME_TARGET "/pulse/native"

#define DS_PW_GUEST_RUNTIME \
    "/run/wayland/pipewire"

#define DS_PW_GUEST_PULSE \
    "unix:/run/wayland/pipewire/pulse/native"

static int ds_pipewire_disable_guest_pulse(void)
{
    static const char *const units[] = {
        "pulseaudio.service",
        "pulseaudio.socket",
        "pipewire-pulse.service",
        "pipewire-pulse.socket",
    };

    const char *dir = "etc/systemd/user";

    if (mkdir_p(dir, 0755) < 0) {
        ds_warn("[PipeWire] cannot create user unit directory: %s",
                strerror(errno));
        return -1;
    }

    for (size_t i = 0;
         i < sizeof(units) / sizeof(units[0]);
         ++i) {

        char path[256];
        struct stat st;

        int n = snprintf(path, sizeof(path),
                         "%s/%s", dir, units[i]);

        if (n < 0 || (size_t)n >= sizeof(path)) {
            errno = ENAMETOOLONG;
            return -1;
        }

        if (lstat(path, &st) == 0) {
            if (S_ISLNK(st.st_mode)) {
                char target[256];

                ssize_t len = readlink(
                    path, target, sizeof(target) - 1);

                if (len < 0)
                    return -1;

                target[len] = '\0';

                if (strcmp(target, "/dev/null") == 0)
                    continue;
            }

            ds_warn("[PipeWire] preserving existing unit: /%s",
                    path);
            return -1;
        }

        if (errno != ENOENT)
            return -1;

        if (symlink("/dev/null", path) < 0) {
            ds_warn("[PipeWire] mask failed: /%s: %s",
                    path, strerror(errno));
            return -1;
        }

        ds_log("[PipeWire] guest unit masked: %s",
               units[i]);
    }

    return 0;
}


static int ds_pipewire_install_environmentd(void)
{
    const char *path =
        "etc/environment.d/90-droidspaces-pipewire.conf";

    const char *tmp_path =
        "etc/environment.d/.90-droidspaces-pipewire.conf.tmp";

    FILE *fp;

    if (mkdir_p("etc/environment.d", 0755) < 0) {
        fprintf(stderr,
                "[pipewire] cannot create environment.d directory\n");
        return -1;
    }

    fp = fopen(tmp_path, "w");
    if (!fp) {
        fprintf(stderr,
                "[pipewire] cannot write environment.d configuration\n");
        return -1;
    }

    if (fprintf(fp,
                "# Droidspaces Android-side PipeWire client environment\n"
                "PIPEWIRE_RUNTIME_DIR=/run/wayland/pipewire\n"
                "PIPEWIRE_REMOTE=pipewire-0\n"
                "PULSE_SERVER=unix:/run/wayland/pipewire/pulse/native\n"
                ) < 0) {
        fclose(fp);
        unlink(tmp_path);
        return -1;
    }

    if (fclose(fp) != 0) {
        unlink(tmp_path);
        return -1;
    }

    if (chmod(tmp_path, 0644) < 0) {
        unlink(tmp_path);
        return -1;
    }

    if (rename(tmp_path, path) < 0) {
        unlink(tmp_path);
        return -1;
    }

    return 0;
}

static int ds_pipewire_install_pulse_client(void)
{
    const char *dir = "etc/pulse/client.conf.d";
    const char *path =
        "etc/pulse/client.conf.d/90-droidspaces.conf";

    if (mkdir_p(dir, 0755) < 0)
        return -1;

    FILE *fp = fopen(path, "w");

    if (!fp) {
        ds_warn("[PipeWire] pulse client config failed: %s",
                strerror(errno));
        return -1;
    }

    int written = fprintf(fp,
        "# Droidspaces Android Pulse server\n"
        "default-server = "
        DS_PW_GUEST_PULSE "\n"
        "autospawn = no\n"
    );

    int closed = fclose(fp);

    if (written < 0 || closed != 0) {
        ds_warn("[PipeWire] pulse client config write failed");
        return -1;
    }

    ds_log("[PipeWire] pulse client configured: /%s", path);

    return 0;
}

/*
 * CONTEXT NOTE:
 * Hanya environment client yang diberikan ke guest.
 *
 * XDG_RUNTIME_DIR tidak diubah karena tetap dibutuhkan
 * oleh systemd --user, D-Bus, KWin dan session desktop.
 */
int ds_pipewire_env_restore(void)
{
    struct stat st;

    if (stat(DS_PW_GUEST_RUNTIME "/pipewire-0", &st) < 0 ||
        !S_ISSOCK(st.st_mode))
        return -1;

    if (stat(DS_PW_GUEST_RUNTIME "/pulse/native", &st) < 0 ||
        !S_ISSOCK(st.st_mode))
        return -1;

    if (setenv("PIPEWIRE_RUNTIME_DIR",
               DS_PW_GUEST_RUNTIME, 1) < 0 ||
        setenv("PIPEWIRE_REMOTE",
               "pipewire-0", 1) < 0 ||
        setenv("PULSE_SERVER",
               DS_PW_GUEST_PULSE, 1) < 0) {

        ds_warn("[PipeWire] environment setup failed: %s",
                strerror(errno));
        return -1;
    }

    ds_log("[PipeWire] guest environment configured");

    return 0;
}

/*
 * BEFORE:
 *
 * ds_pipewire_bind_socket(
 *     DS_PW_SOCKET_SOURCE,
 *     DS_PW_SOCKET_TARGET);
 *
 * ds_pipewire_bind_socket(
 *     DS_PW_PULSE_SOURCE,
 *     DS_PW_PULSE_TARGET);
 *
 * AFTER:
 *
 * Satu directory bind untuk seluruh runtime PipeWire.
 * Tidak ada individual socket bind.
 */

int ds_setup_pipewire_socket(void)
{
    struct stat st;

    /*
     * CONTEXT NOTE:
     * PipeWire host lifecycle dimiliki Kotlin.
     *
     * Android:
     *   DS_APP_SRC/pipewire-run
     *
     * Guest:
     *   /run/wayland/pipewire
     *
     * Directory bind mempertahankan akses terhadap socket
     * yang dibuat ulang ketika host PipeWire restart.
     */

    /* Host audio runtime bersifat opsional. */
    if (stat(DS_PW_RUNTIME_SOURCE, &st) < 0 ||
        !S_ISDIR(st.st_mode)) {

        ds_log("[PipeWire] host runtime unavailable: %s",
               DS_PW_RUNTIME_SOURCE);
        return 0;
    }

    /* Validasi native PipeWire socket. */
    if (stat(DS_PW_SOCKET_SOURCE, &st) < 0 ||
        !S_ISSOCK(st.st_mode)) {

        ds_warn("[PipeWire] native socket unavailable: %s",
                DS_PW_SOCKET_SOURCE);
        return -1;
    }

    /*
     * Android dan guest menggunakan UID berbeda.
     * Jangan melakukan chown socket ke UID guest.
     */
    if ((st.st_mode & 0777) != 0666) {

        if (chmod(DS_PW_SOCKET_SOURCE, 0666) < 0) {

            ds_warn("[PipeWire] native socket chmod failed: %s",
                    strerror(errno));
            return -1;
        }
    }

    /* Validasi PulseAudio-compatible socket. */
    if (stat(DS_PW_PULSE_SOURCE, &st) < 0 ||
        !S_ISSOCK(st.st_mode)) {

        ds_warn("[PipeWire] pulse socket unavailable: %s",
                DS_PW_PULSE_SOURCE);
        return -1;
    }

    if ((st.st_mode & 0777) != 0666) {

        if (chmod(DS_PW_PULSE_SOURCE, 0666) < 0) {

            ds_warn("[PipeWire] pulse socket chmod failed: %s",
                    strerror(errno));
            return -1;
        }
    }

    /*
     * CONTEXT NOTE:
     * Buat hanya mountpoint runtime.
     *
     * Directory pulse dan seluruh socket berasal
     * langsung dari runtime Android.
     */
    if (mkdir_p(DS_PW_RUNTIME_TARGET, 0755) < 0) {

        ds_warn("[PipeWire] runtime mountpoint failed: %s",
                strerror(errno));
        return -1;
    }

    /*
     * AFTER:
     * Directory bind, mengikuti mekanisme wayland.c.
     */
    if (mount(DS_PW_RUNTIME_SOURCE,
              DS_PW_RUNTIME_TARGET,
              NULL,
              MS_BIND,
              NULL) < 0) {

        ds_warn("[PipeWire] runtime bind failed: %s -> /%s: %s",
                DS_PW_RUNTIME_SOURCE,
                DS_PW_RUNTIME_TARGET,
                strerror(errno));
        return -1;
    }

    ds_log("[PipeWire] runtime directory exposed: %s -> /%s",
           DS_PW_RUNTIME_SOURCE,
           DS_PW_RUNTIME_TARGET);

    /*
     * CONTEXT NOTE:
     * Konfigurasi client tetap dibuat di rootfs guest.
     * Tidak menggunakan konfigurasi host Android.
     */
    if (ds_pipewire_disable_guest_pulse() < 0 ||
        ds_pipewire_install_pulse_client() < 0 ||
        ds_pipewire_install_environmentd() < 0) {

        ds_warn("[PipeWire] guest audio configuration failed");

        umount2(DS_PW_RUNTIME_TARGET, MNT_DETACH);
        return -1;
    }

    /*
     * Environment proses boot.
     * Dipulihkan kembali setelah clearenv().
     */
    if (ds_pipewire_env_restore() < 0) {

        ds_warn("[PipeWire] guest environment setup failed");

        umount2(DS_PW_RUNTIME_TARGET, MNT_DETACH);
        return -1;
    }

    ds_log("[PipeWire] native socket available: /%s",
           DS_PW_SOCKET_TARGET);

    ds_log("[PipeWire] pulse socket available: /%s",
           DS_PW_PULSE_TARGET);

    ds_log("[PipeWire] guest audio integration ready");

    return 0;
}
void ds_pipewire_env_save(FILE *f)
{
    struct stat st;

    if (!f)
        return;

    if (stat(DS_PW_GUEST_RUNTIME "/pipewire-0", &st) < 0 ||
        !S_ISSOCK(st.st_mode))
        return;

    if (stat(DS_PW_GUEST_RUNTIME "/pulse/native", &st) < 0 ||
        !S_ISSOCK(st.st_mode))
        return;

    if (fprintf(f,
                "export PIPEWIRE_RUNTIME_DIR='%s'\n"
                "export PIPEWIRE_REMOTE='pipewire-0'\n"
                "export PULSE_SERVER='%s'\n",
                DS_PW_GUEST_RUNTIME,
                DS_PW_GUEST_PULSE) < 0) {

        ds_warn("[PipeWire] environment export failed");
        return;
    }

    ds_log("[PipeWire] guest environment persisted");
}
