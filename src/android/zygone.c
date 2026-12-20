/*
 *
 * BEFORE:
 * Wayland socket setup always uses Trierarch.
 *
 * AFTER:
 * Zygone has its own runtime directory and environment.
 *
 * CONTEXT NOTE:
 * Called before pivot_root(), while Android host paths
 * are still accessible.
 */

#define DS_ZYGONE_RUNTIME_SRC "/data/local/zygone"
#define DS_ZYGONE_RUNTIME_DST "run/zygone"

#define DS_ZYGONE_SOCKET_SRC \
    DS_ZYGONE_RUNTIME_SRC "/wayland-0"

#define DS_ZYGONE_DISPLAY \
    "/run/zygone/wayland-0"

int ds_zygone_setup_socket(void)
{
    struct stat st;

    /* Validate host runtime directory. */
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
