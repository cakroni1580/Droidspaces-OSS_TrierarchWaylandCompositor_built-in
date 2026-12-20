/* BEFORE → AFTER
 *
 * BEFORE:
 * Only runtime bind mount and environment setup.
 *
 * AFTER:
 * Check binary -> stop -> start -> bind runtime -> environment.
 *
 * CONTEXT NOTE:
 * Zygone is a single global compositor.
 * Container name is fixed to "test".
 * Called before pivot_root(), while Android paths are accessible.
 *
 * Trierarch wayland.c remains unchanged.
 */
#define _GNU_SOURCE
#include "droidspaces.h"

#include "internal.h"

#include "core/core.h"
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#define DS_ZYGONE_BINARY_DIR  "/data/local/tmp"
#define DS_ZYGONE_BINARY      DS_ZYGONE_BINARY_DIR "/zygone"

#define DS_ZYGONE_RUNTIME_SRC "/data/local/zygone"
#define DS_ZYGONE_RUNTIME_DST "run/zygone"

#define DS_ZYGONE_SOCKET_SRC \
    DS_ZYGONE_RUNTIME_SRC "/wayland-0"

#define DS_ZYGONE_DISPLAY \
    "/run/zygone/wayland-0"

/*
 * CONTEXT NOTE:
 * Execute the actual binary without a shell.
 * Wait for the CLI command to return before continuing.
 */
static int ds_zygone_command(int start)
{
    pid_t pid = fork();

    if (pid < 0) {
        ds_warn("[Zygone] fork failed: %s",
                strerror(errno));
        return -1;
    }

    if (pid == 0) {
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
                start ? "start -n test" : "stop");
        return -1;
    }

    int code = WEXITSTATUS(status);

    ds_log("[Zygone] command=%s exit=%d",
           start ? "start -n test" : "stop",
           code);

    return code == 0 ? 0 : -1;
}

/*
 * CONTEXT NOTE:
 * Zygone uses one global lifecycle, not one process per container.
 *
 * A nonzero stop result is allowed because there may be
 * no previous instance running.
 */
static int ds_zygone_start_host(void)
{
    struct stat st;

    if (stat(DS_ZYGONE_BINARY, &st) < 0) {
        ds_warn("[Zygone] binary unavailable: %s: %s",
                DS_ZYGONE_BINARY, strerror(errno));
        return -1;
    }

    if (!S_ISREG(st.st_mode)) {
        ds_warn("[Zygone] binary is not a regular file: %s",
                DS_ZYGONE_BINARY);
        return -1;
    }

    if (access(DS_ZYGONE_BINARY, X_OK) < 0) {
        ds_warn("[Zygone] binary not executable: %s: %s",
                DS_ZYGONE_BINARY, strerror(errno));
        return -1;
    }

    ds_log("[Zygone] binary available: %s",
           DS_ZYGONE_BINARY);

    ds_log("[Zygone] stopping previous global instance");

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

    /*
     * CONTEXT NOTE:
     * Start Zygone before checking the runtime directory.
     * The binary may create the directory during startup.
     */
    if (ds_zygone_start_host() < 0) {
        ds_warn("[Zygone] lifecycle setup failed");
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
     * Bind the directory, not the individual socket inode.
     * This allows a recreated socket to remain visible.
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
     * Socket creation may be asynchronous after start.
     * Do not require the socket inode at this stage.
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
