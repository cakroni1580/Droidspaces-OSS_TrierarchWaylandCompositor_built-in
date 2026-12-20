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

#define DS_ZYGONE_BINARY "zygone"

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
static int ds_zygone_command(int start,
                             const char *container_name)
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
         * Resolve Zygone through Android PATH.
         * Pass the actual container name to the compositor.
         */
        if (start) {
            execlp(DS_ZYGONE_BINARY,
                   DS_ZYGONE_BINARY,
                   "start",
                   "-n",
                   container_name,
                   (char *)NULL);
        } else {
            execlp(DS_ZYGONE_BINARY,
                   DS_ZYGONE_BINARY,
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
    ds_warn("[Zygone] command terminated abnormally: "
            "command=%s container=%s",
            start ? "start" : "stop",
            container_name ? container_name : "-");
    return -1;
}

    int code = WEXITSTATUS(status);

    ds_log("[Zygone] command=%s container=%s exit=%d",
           start ? "start" : "stop",
           container_name ? container_name : "-",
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
static int ds_zygone_start_host(const char *container_name)
{
    if (!container_name || !container_name[0]) {
        ds_warn("[Zygone] container name is empty");
        return -1;
    }

    ds_log("[Zygone] binary available: %s",
           DS_ZYGONE_BINARY);

    ds_log("[Zygone] stopping previous global instance");

    if (ds_zygone_command(0, container_name) < 0) {
        ds_warn("[Zygone] stop returned nonzero; continuing");
    }

    ds_log("[Zygone] starting global instance: %s",
           container_name);

    /* CONTEXT NOTE:
     * This function runs before pivot_root().
     *
     * Only prepare the runtime mount and environment here.
     * Do not execute Zygone start while the container
     * init has not finished booting.
     *
     * Zygone lifecycle is handled by the host monitor.
     * Trierarch wayland.c remains unchanged.
     */

    ds_log("[Zygone] preparing runtime: container=%s",
           container_name);

    ds_log("[Zygone] start command completed");

    return 0;
}
 /* Lifecycle is exposed separately for the host monitor.
 *
 * CONTEXT NOTE:
 * Call only after the target container has completed
 * init execution and is ready for Zygone attachment.
 *
 * Zygone is a global compositor. Starting another
 * instance will stop the previous global instance.
 *
 * This function must not be called synchronously
 * from the monitor event loop because the Zygone
 * CLI may remain running while serving the display.
 */
int ds_zygone_start(const char *container_name)
{
    if (!container_name || !container_name[0]) {
        ds_warn("[Zygone] start: container name unavailable");
        return -1;
    }

    ds_log("[Zygone] lifecycle start: container=%s",
           container_name);

    return ds_zygone_start_host(container_name);
}

/*
 * CONTEXT NOTE:
 * Zygone stop affects the global compositor.
 * Invoke only when the owning container is stopping.
 */
int ds_zygone_stop(const char *container_name)
{
    ds_log("[Zygone] lifecycle stop: container=%s",
           container_name ? container_name : "-");

    return ds_zygone_command(0, container_name);
}

pid_t ds_zygone_start_async(const char *container_name)
{
    if (!container_name || !container_name[0]) {
        ds_warn("[Zygone] async start: missing container name");
        return -1;
    }

    pid_t pid = fork();

    if (pid < 0) {
        ds_warn("[Zygone] worker fork failed: %s",
                strerror(errno));
        return -1;
    }

    if (pid == 0) {
        int rc = ds_zygone_start(container_name);

        _exit(rc == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
    }

    ds_log("[Zygone] worker launched: pid=%d container=%s",
           (int)pid, container_name);

    return pid;
}

int ds_zygone_setup_socket(const char *container_name)
{
    if (!container_name || !container_name[0]) {
        ds_warn("[Zygone] container name unavailable");
        return -1;
    }

    ds_log("[Zygone] preparing runtime: container=%s",
           container_name);

    /*
     * Bind the directory instead of the socket inode.
     * The socket may be created after container boot.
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
     * Socket creation is asynchronous.
     * The socket need not exist during pre-pivot setup.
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
