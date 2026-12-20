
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

static int ds_zygone_start_host(const char *container_name)
{
    if (!container_name || !container_name[0]) {
        ds_warn("[Zygone] container name is empty");
        return -1;
    }

    ds_log("[Zygone] stopping previous global instance");

    if (ds_zygone_command(0, container_name) < 0) {
        ds_warn("[Zygone] stop returned nonzero; continuing");
    }

    ds_log("[Zygone] starting global instance: container=%s",
           container_name);

    
    if (ds_zygone_command(1, container_name) < 0) {
        ds_warn("[Zygone] start failed: container=%s",
                container_name);
        return -1;
    }

    ds_log("[Zygone] start command exited successfully: container=%s",
           container_name);

    return 0;
}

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

    
    setenv("QT_QPA_PLATFORM", "wayland", 1);
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    unsetenv("WAYLAND_DISPLAY");
    setenv("WAYLAND_DISPLAY", "/run/zygone/wayland-0", 1);

    setenv("KWIN_COMPOSE", "Q", 1);
    setenv("KWIN_OPENGL_INTERFACE", "egl", 1);
    setenv("WLR_BACKENDS", "wayland", 1);

    ds_log("[Zygone] WAYLAND_DISPLAY=%s",
           "/run/zygone/wayland-0");

    return 0;
}
