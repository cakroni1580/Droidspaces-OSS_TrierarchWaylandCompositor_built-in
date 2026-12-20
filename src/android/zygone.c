#include "droidspaces.h"
#include "internal.h"

#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <unistd.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>

#define DS_ZYGONE_RUNTIME_SRC "/data/local/zygone"
#define DS_ZYGONE_RUNTIME_DST "run/zygone"

#define DS_ZYGONE_SOCKET_SRC \
    DS_ZYGONE_RUNTIME_SRC "/wayland-0"

#define DS_ZYGONE_DISPLAY \
    "/run/zygone/wayland-0"

/* BEFORE → AFTER
 *
 * BEFORE:
 * Only socket mounting and environment setup.
 *
 * AFTER:
 * Validate binary, stop previous instance, then start Zygone.
 *
 * CONTEXT NOTE:
 * Zygone is a single global host compositor.
 * The container name is intentionally fixed to "test".
 *
 * Execute before pivot_root(), while Android host paths
 * and Android executable loader are still accessible.
 */

#define DS_ZYGONE_BINARY_DIR "/data/local/tmp"
#define DS_ZYGONE_BINARY     DS_ZYGONE_BINARY_DIR "/zygone"

static int ds_zygone_command(int start)
{
    pid_t pid = fork();

    if (pid < 0) {
        ds_warn("[Zygone] fork failed: %s",
                strerror(errno));
        return -1;
    }

    if (pid == 0) {
        /*
         * CONTEXT NOTE:
         * Match execution from /data/local/tmp:
         *
         * ./zygone stop
         * ./zygone start -n "test"
         */
        if (chdir(DS_ZYGONE_BINARY_DIR) < 0)
            _exit(126);

        if (start) {
            execl(DS_ZYGONE_BINARY,
                  "zygone",
                  "start",
                  "-n",
                  "test",
                  (char *)NULL);
        } else {
            execl(DS_ZYGONE_BINARY,
                  "zygone",
                  "stop",
                  (char *)NULL);
        }

        _exit(127);
    }

    int status;
    pid_t result;

    do {
        result = waitpid(pid, &status, 0);
    } while (result < 0 && errno == EINTR);

    if (result < 0) {
        ds_warn("[Zygone] waitpid failed: %s",
                strerror(errno));
        return -1;
    }

    if (!WIFEXITED(status)) {
        ds_warn("[Zygone] command terminated abnormally: %s",
                start ? "start" : "stop");
        return -1;
    }

    int code = WEXITSTATUS(status);

    ds_log("[Zygone] command=%s exit=%d",
           start ? "start -n test" : "stop",
           code);

    return code == 0 ? 0 : -1;
}

static int ds_zygone_start_host(void)
{
    struct stat st;

    /* CONTEXT NOTE:
     * Never execute lifecycle commands when binary is missing.
     */
    if (stat(DS_ZYGONE_BINARY, &st) < 0) {
        ds_warn("[Zygone] binary unavailable: %s: %s",
                DS_ZYGONE_BINARY, strerror(errno));
        return -1;
    }

    if (!S_ISREG(st.st_mode) ||
        access(DS_ZYGONE_BINARY, X_OK) < 0) {
        ds_warn("[Zygone] binary is not executable: %s",
                DS_ZYGONE_BINARY);
        return -1;
    }

    ds_log("[Zygone] binary available: %s",
           DS_ZYGONE_BINARY);

    /*
     * CONTEXT NOTE:
     * Stop may return nonzero when no previous instance exists.
     * Continue to start in that case.
     */
    ds_log("[Zygone] stopping previous instance");

    if (ds_zygone_command(0) < 0) {
        ds_warn("[Zygone] stop returned nonzero; continuing");
    }

    ds_log("[Zygone] starting global instance: test");

    if (ds_zygone_command(1) < 0) {
        ds_warn("[Zygone] start failed");
        return -1;
    }

    ds_log("[Zygone] start command completed");

    return 0;
}

int ds_zygone_setup_socket(void)
{
    struct stat st;

    if (ds_zygone_start_host() < 0) {
        ds_warn("[Zygone] host lifecycle setup failed");
        return -1;
    }

    if (stat(DS_ZYGONE_RUNTIME_SRC, &st) < 0 ||
        !S_ISDIR(st.st_mode)) {
        ds_warn("[Zygone] runtime directory unavailable: %s",
                DS_ZYGONE_RUNTIME_SRC);
        return -1;
    }

    /*
     * CONTEXT NOTE:
     * Zygone owns its socket lifecycle.
     * Do not create a regular file as a socket substitute.
     *
     * The runtime directory can be mounted before the
     * compositor creates its socket.
     */

    if (mkdir_p(DS_ZYGONE_RUNTIME_DST, 0777) < 0) {
        ds_warn("[Zygone] mkdir failed: %s: %s",
                DS_ZYGONE_RUNTIME_DST,
                strerror(errno));
        return -1;
    }

    if (mount(DS_ZYGONE_RUNTIME_SRC,
              DS_ZYGONE_RUNTIME_DST,
              NULL,
              MS_BIND,
              NULL) < 0) {
        ds_warn("[Zygone] runtime bind failed: %s",
                strerror(errno));
        return -1;
    }

    ds_log("[Zygone] runtime exposed: %s -> /%s",
           DS_ZYGONE_RUNTIME_SRC,
           DS_ZYGONE_RUNTIME_DST);

    /*
     * CONTEXT NOTE:
     * Do not require wayland-0 to exist here.
     * The host controller may start Zygone after
     * the container has completed its boot sequence.
     */

    setenv("QT_QPA_PLATFORM", "wayland", 1);
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    setenv("WAYLAND_DISPLAY", DS_ZYGONE_DISPLAY, 1);

    setenv("KWIN_COMPOSE", "Q", 1);
    setenv("KWIN_OPENGL_INTERFACE", "egl", 1);
    setenv("WLR_BACKENDS", "wayland", 1);

    ds_log("[Zygone] WAYLAND_DISPLAY=%s",
           DS_ZYGONE_DISPLAY);

    return 0;
}
