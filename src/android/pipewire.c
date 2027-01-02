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
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <limits.h>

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

static int ds_pipewire_socket_ready(const char *path)
{
    struct sockaddr_un addr;
    int fd;
    int saved_errno;

    if (!path || strlen(path) >= sizeof(addr.sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;

    memcpy(addr.sun_path, path, strlen(path) + 1);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        saved_errno = errno;
        close(fd);
        errno = saved_errno;
        return -1;
    }

    close(fd);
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
     * Host runtime disiapkan Kotlin sebelum container start.
     *
     * Rust contract:
     *   runtime/             0711
     *   runtime/pulse/       0711
     *   runtime/pipewire-0   0666
     *   runtime/pulse/native 0666
     *
     * C hanya memvalidasi dan menyiapkan permission untuk bind.
     * Tidak membuat ulang runtime karena inode directory harus
     * tetap sama dengan runtime yang dikelola Kotlin.
     */

    if (stat(DS_PW_RUNTIME_SOURCE, &st) < 0 ||
        !S_ISDIR(st.st_mode)) {

        ds_log("[PipeWire] host runtime unavailable: %s",
               DS_PW_RUNTIME_SOURCE);
        return 0;
    }

    if (chmod(DS_PW_RUNTIME_SOURCE, 0711) < 0) {
        ds_warn("[PipeWire] runtime chmod failed: %s",
                strerror(errno));
        return -1;
    }

    char pulse_dir[PATH_MAX];

    int pulse_len = snprintf(
        pulse_dir, sizeof(pulse_dir),
        "%s/pulse", DS_PW_RUNTIME_SOURCE);

    if (pulse_len < 0 ||
        (size_t)pulse_len >= sizeof(pulse_dir)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    if (stat(pulse_dir, &st) < 0 || !S_ISDIR(st.st_mode)) {
        ds_warn("[PipeWire] pulse runtime directory unavailable");
        return -1;
    }

    if (chmod(pulse_dir, 0711) < 0) {
        ds_warn("[PipeWire] pulse directory chmod failed: %s",
                strerror(errno));
        return -1;
    }

    /* Native PipeWire socket: inode + live listener. */
    if (stat(DS_PW_SOCKET_SOURCE, &st) < 0 ||
        !S_ISSOCK(st.st_mode)) {

        ds_warn("[PipeWire] native socket unavailable: %s",
                DS_PW_SOCKET_SOURCE);
        return -1;
    }

    if (ds_pipewire_socket_ready(DS_PW_SOCKET_SOURCE) < 0) {
        ds_warn("[PipeWire] native socket is not accepting connections: %s: %s",
                DS_PW_SOCKET_SOURCE, strerror(errno));
        return -1;
    }

    if (chmod(DS_PW_SOCKET_SOURCE, 0666) < 0) {
        ds_warn("[PipeWire] native socket chmod failed: %s",
                strerror(errno));
        return -1;
    }

    /* Pulse socket: inode + live listener. */
    if (stat(DS_PW_PULSE_SOURCE, &st) < 0 ||
        !S_ISSOCK(st.st_mode)) {

        ds_warn("[PipeWire] pulse socket unavailable: %s",
                DS_PW_PULSE_SOURCE);
        return -1;
    }

    if (ds_pipewire_socket_ready(DS_PW_PULSE_SOURCE) < 0) {
        ds_warn("[PipeWire] pulse socket is not accepting connections: %s: %s",
                DS_PW_PULSE_SOURCE, strerror(errno));
        return -1;
    }

    if (chmod(DS_PW_PULSE_SOURCE, 0666) < 0) {
        ds_warn("[PipeWire] pulse socket chmod failed: %s",
                strerror(errno));
        return -1;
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
     * CONTEXT NOTE:
     * Guest configuration dikerjakan sebelum bind.
     *
     * Tidak melakukan umount rollback terhadap runtime yang sudah
     * terekspos. Mount baru dilakukan setelah konfigurasi berhasil.
     */
    if (ds_pipewire_disable_guest_pulse() < 0 ||
        ds_pipewire_install_pulse_client() < 0 ||
        ds_pipewire_install_environmentd() < 0) {

        ds_warn("[PipeWire] guest audio configuration failed");
        return -1;
    }

    /*
     * Satu directory bind untuk seluruh runtime.
     * Socket yang dibuat ulang di dalam directory host tetap terlihat
     * melalui mount ini selama directory inode tidak diganti.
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

    ds_log("[PipeWire] runtime mount retained for post-pivot restore");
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
