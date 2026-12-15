/*
 * Droidspaces v7 - Wayland compositor socket integration
 *
 * Bridges the Android compositor socket directly into the container.
 * Enables read/write access for root and regular container users.
 *
 * Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#define _GNU_SOURCE
#include "droidspaces.h"

#include "internal.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

/*
 * Context:
 * Renderer environment is stored by Android SharedPreferences in:
 * /data/data/com.droidspaces.app/shared_prefs/
 * wayland_runtime_settings.xml
 *
 * Read only the renderer_environment string. Do not replace the
 * existing Wayland/container environment with a new environment.
 */

#define DS_RENDERER_PREFS_XML \
    "/data/data/com.droidspaces.app/shared_prefs/wayland_runtime_settings.xml"

#define DS_RENDERER_XML_MAX (64 * 1024)

static char *ds_trim(char *str) {
    while (*str && isspace((unsigned char)*str))
        str++;

    char *end = str + strlen(str);

    while (end > str && isspace((unsigned char)end[-1]))
        *--end = '\0';

    return str;
}

/*
 * CONTEXT NOTE:
 * VirGL payload is already available through DS_APP_DST.
 *
 * This code does not extract APK assets, copy files, or execute
 * binaries. It only bind-mounts the existing payload into the
 * Wayland runtime when graphics_renderer == "virgl".
 */

#define DS_VIRGL_SOURCE DS_APP_DST "/virgl"
#define DS_VIRGL_RUNTIME "run/wayland/socket"

typedef struct {
    const char *source;
    const char *destination;
} ds_virgl_mount_entry;

static const ds_virgl_mount_entry ds_virgl_mounts[] = {
    {
        "bin/virgl_test_server_android",
        "bin/virgl_test_server_android"
    },
    {
        "bin/virgl_render_server",
        "bin/virgl_render_server"
    },
    {
        "lib/libvirglrenderer.so",
        "lib/libvirglrenderer.so"
    },
    {
        "lib/libepoxy.so",
        "lib/libepoxy.so"
    },
    {
        "angle/vulkan/libEGL_angle.so",
        "angle/vulkan/libEGL_angle.so"
    },
    {
        "angle/vulkan/libGLESv1_CM_angle.so",
        "angle/vulkan/libGLESv1_CM_angle.so"
    },
    {
        "angle/vulkan/libGLESv2_angle.so",
        "angle/vulkan/libGLESv2_angle.so"
    },
    {
        "angle/vulkan/libfeature_support_angle.so",
        "angle/vulkan/libfeature_support_angle.so"
    }
};

/*
 * Read the actual graphics_renderer preference.
 *
 * Return:
 *   1 = virgl
 *   0 = another renderer
 *  -1 = preference unavailable or invalid
 */
static int ds_is_virgl_renderer_selected(void) {
    FILE *file = fopen(DS_RENDERER_PREFS_XML, "r");

    if (!file) {
        ds_warn("[Wayland][VirGL] cannot open renderer preferences: %s",
                strerror(errno));
        return -1;
    }

    char xml[DS_RENDERER_XML_MAX];

    size_t length = fread(xml, 1, sizeof(xml) - 1, file);
    int read_error = ferror(file);
    int extra = fgetc(file);

    fclose(file);

    if (read_error || extra != EOF) {
        ds_warn("[Wayland][VirGL] invalid or oversized preferences XML");
        return -1;
    }

    xml[length] = '\0';

    const char *tag =
        "<string name=\"graphics_renderer\">";

    char *content = strstr(xml, tag);

    if (!content) {
        ds_warn("[Wayland][VirGL] graphics_renderer preference not found");
        return -1;
    }

    content += strlen(tag);

    char *end = strstr(content, "</string>");

    if (!end) {
        ds_warn("[Wayland][VirGL] graphics_renderer XML entry incomplete");
        return -1;
    }

    *end = '\0';

    char *renderer = ds_trim(content);

    int enabled = strcmp(renderer, "virgl") == 0;

    ds_log("[Wayland][VirGL] selected renderer: %s", renderer);

    return enabled ? 1 : 0;
}

/*
 * Unmount only destinations owned by the VirGL deployment.
 *
 * These mountpoints are dedicated to the VirGL payload.
 */
static void ds_unmount_virgl_payload(void) {
    for (size_t i = 0;
         i < sizeof(ds_virgl_mounts) / sizeof(ds_virgl_mounts[0]);
         i++) {

        char destination[PATH_MAX];

        int len = snprintf(
            destination,
            sizeof(destination),
            "%s/%s",
            DS_VIRGL_RUNTIME,
            ds_virgl_mounts[i].destination
        );

        if (len < 0 || (size_t)len >= sizeof(destination))
            continue;

        if (umount2(destination, MNT_DETACH) == 0) {
            ds_log("[Wayland][VirGL] unmounted: %s", destination);
        } else if (errno != EINVAL && errno != ENOENT) {
            ds_warn("[Wayland][VirGL] unmount failed: %s: %s",
                    destination, strerror(errno));
        }
    }
}

/*
 * Bind one existing source file to its runtime destination.
 *
 * Destination placeholder files are created before MS_BIND because
 * Linux requires the target of a file bind mount to exist.
 */
static int ds_bind_virgl_file(
    const char *source_relative,
    const char *destination_relative
) {
    char source[PATH_MAX];
    char destination[PATH_MAX];

    int source_len = snprintf(
        source,
        sizeof(source),
        "%s/%s",
        DS_VIRGL_SOURCE,
        source_relative
    );

    int destination_len = snprintf(
        destination,
        sizeof(destination),
        "%s/%s",
        DS_VIRGL_RUNTIME,
        destination_relative
    );

    if (source_len < 0 ||
        (size_t)source_len >= sizeof(source) ||
        destination_len < 0 ||
        (size_t)destination_len >= sizeof(destination)) {
        ds_warn("[Wayland][VirGL] payload path exceeds PATH_MAX");
        return -1;
    }

    struct stat source_st;

    if (lstat(source, &source_st) < 0 ||
        !S_ISREG(source_st.st_mode)) {
        ds_warn("[Wayland][VirGL] source file unavailable: %s",
                source);
        return -1;
    }

    int fd = open(
        destination,
        O_CREAT | O_WRONLY | O_CLOEXEC | O_NOFOLLOW,
        source_st.st_mode & 0777
    );

    if (fd < 0) {
        ds_warn("[Wayland][VirGL] cannot prepare mountpoint %s: %s",
                destination, strerror(errno));
        return -1;
    }

    struct stat destination_st;

    if (fstat(fd, &destination_st) < 0 ||
        !S_ISREG(destination_st.st_mode)) {
        ds_warn("[Wayland][VirGL] invalid file mountpoint: %s",
                destination);
        close(fd);
        return -1;
    }

    close(fd);

    if (mount(source, destination, NULL, MS_BIND, NULL) < 0) {
        ds_warn("[Wayland][VirGL] bind mount failed: %s -> %s: %s",
                source, destination, strerror(errno));
        return -1;
    }

    ds_log("[Wayland][VirGL] bind mounted: %s -> %s",
           source, destination);

    return 0;
}

/*
 * Deploy VirGL payload according to graphics_renderer.
 *
 * No process execution occurs here.
 */
static int ds_setup_virgl_payload(void) {
    int selected = ds_is_virgl_renderer_selected();

    if (selected != 1) {
        /*
         * CONTEXT NOTE:
         * VirGL payload must not remain mounted when another renderer
         * is selected or when the preference cannot be validated.
         */
        ds_unmount_virgl_payload();

        ds_log("[Wayland][VirGL] deployment skipped");
        return 0;
    }

    /*
     * Remove previous mounts before preparing a fresh deployment.
     * This avoids stacking duplicate bind mounts on repeated setup.
     */
    ds_unmount_virgl_payload();

    if (mkdir_p(DS_VIRGL_RUNTIME "/bin", 0755) < 0 ||
        mkdir_p(DS_VIRGL_RUNTIME "/lib", 0755) < 0 ||
        mkdir_p(DS_VIRGL_RUNTIME "/angle/vulkan", 0755) < 0) {

        ds_warn("[Wayland][VirGL] failed to create runtime directories");
        return -1;
    }

    const size_t count =
        sizeof(ds_virgl_mounts) / sizeof(ds_virgl_mounts[0]);

    for (size_t i = 0; i < count; i++) {
        if (ds_bind_virgl_file(
                ds_virgl_mounts[i].source,
                ds_virgl_mounts[i].destination
            ) < 0) {

            ds_warn("[Wayland][VirGL] deployment incomplete; rolling back");

            ds_unmount_virgl_payload();
            return -1;
        }
    }

    ds_log("[Wayland][VirGL] payload deployment completed: %zu files",
           count);

    return 0;
}


/*
 * Decode XML entities produced by Android SharedPreferences.
 * In particular, &#10; becomes a real newline.
 */
static void ds_decode_xml_entities(char *str) {
    char *src = str;
    char *dst = str;

    while (*src) {
        if (strncmp(src, "&#10;", 5) == 0) {
            *dst++ = '\n';
            src += 5;
        } else if (strncmp(src, "&#13;", 5) == 0) {
            *dst++ = '\r';
            src += 5;
        } else if (strncmp(src, "&#9;", 4) == 0) {
            *dst++ = '\t';
            src += 4;
        } else if (strncmp(src, "&amp;", 5) == 0) {
            *dst++ = '&';
            src += 5;
        } else if (strncmp(src, "&lt;", 4) == 0) {
            *dst++ = '<';
            src += 4;
        } else if (strncmp(src, "&gt;", 4) == 0) {
            *dst++ = '>';
            src += 4;
        } else if (strncmp(src, "&quot;", 6) == 0) {
            *dst++ = '"';
            src += 6;
        } else if (strncmp(src, "&apos;", 6) == 0) {
            *dst++ = '\'';
            src += 6;
        } else {
            *dst++ = *src++;
        }
    }

    *dst = '\0';
}

/*
 * Only accept renderer-related variables generated by
 * RendererSettingWayland.kt.
 *
 * This prevents arbitrary XML content from becoming environment
 * variables inside the container.
 */
static int ds_is_renderer_env_key(const char *key) {
    static const char *allowed[] = {
        "TRIERARCH_RENDERER",
        "TRIERARCH_BUFFER",
        "LIBGL_ALWAYS_SOFTWARE",
        "GALLIUM_DRIVER",
        "MESA_LOADER_DRIVER_OVERRIDE",
        "VTEST_SOCKET_NAME",
        "VTEST_RENDERER_SOCKET_NAME",
        "TRIERARCH_TVG_SOCKET",
        "VN_DEBUG",
        "TURNIP_KMD",
        "FD_FORCE_KGSL",
        "KWIN_COMPOSE",
        "WLR_RENDERER",
        "QT_QUICK_BACKEND",
        "LD_PRELOAD",
    };

    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
        if (strcmp(key, allowed[i]) == 0)
            return 1;
    }

    return 0;
}

/*
 * CONTEXT NOTE:
 * RendererSettingWayland owns the complete renderer-managed
 * environment block. Values are applied exactly as generated.
 *
 * Unrelated environment variables are never modified.
 */
static int ds_set_renderer_env(const char *key, const char *value) {
    return setenv(key, value, 1);
}
/*
 * CONTEXT NOTE:
 * Renderer switching must not inherit stale variables from
 * a previously selected renderer.
 *
 * Only keys owned by RendererSettingWayland are cleared.
 * All unrelated container environment variables remain intact.
 */
static void ds_clear_renderer_environment(void) {
    static const char *managed[] = {
        "TRIERARCH_RENDERER",
        "TRIERARCH_BUFFER",

        "LIBGL_ALWAYS_SOFTWARE",
        "GALLIUM_DRIVER",
        "MESA_LOADER_DRIVER_OVERRIDE",

        "VTEST_SOCKET_NAME",
        "VTEST_RENDERER_SOCKET_NAME",

        "TRIERARCH_TVG_SOCKET",
        "VN_DEBUG",

        "TURNIP_KMD",
        "FD_FORCE_KGSL",

        "QT_QUICK_BACKEND",

        "KWIN_COMPOSE",
        "WLR_RENDERER",
    };

    for (size_t i = 0; i < sizeof(managed) / sizeof(managed[0]); i++) {
        if (unsetenv(managed[i]) < 0) {
            ds_warn("[Wayland] failed to clear renderer variable %s: %s",
                    managed[i], strerror(errno));
        }
    }
}

static int ds_load_renderer_environment(void) {
    FILE *file = fopen(DS_RENDERER_PREFS_XML, "r");

    if (!file) {
        ds_warn("[Wayland] renderer preferences unavailable: %s: %s",
                DS_RENDERER_PREFS_XML, strerror(errno));
        return -1;
    }

    char xml[DS_RENDERER_XML_MAX];

    size_t length = fread(xml, 1, sizeof(xml) - 1, file);
    int read_error = ferror(file);
    fclose(file);

    if (read_error) {
        ds_warn("[Wayland] failed to read renderer preferences");
        return -1;
    }

    xml[length] = '\0';

    const char *tag = "<string name=\"renderer_environment\">";
    char *content = strstr(xml, tag);

    if (!content) {
        ds_warn("[Wayland] renderer_environment entry not found");
        return -1;
    }

    content += strlen(tag);

    char *end = strstr(content, "</string>");

    if (!end) {
        ds_warn("[Wayland] renderer_environment XML entry is incomplete");
        return -1;
    }

    *end = '\0';
    ds_decode_xml_entities(content);
    /*
     * CONTEXT NOTE:
     * Clear stale renderer variables only after a valid
     * renderer_environment entry has been located.
     *
     * If preferences are unavailable or malformed,
     * the existing process environment is preserved.
     */
    ds_clear_renderer_environment();

    int applied = 0;
    char *saveptr = NULL;

    for (char *line = strtok_r(content, "\n", &saveptr);
         line != NULL;
         line = strtok_r(NULL, "\n", &saveptr)) {

        line = ds_trim(line);

        /* Ignore block markers and empty lines. */
        if (!*line || *line == '#')
            continue;

        char *separator = strchr(line, '=');

        if (!separator)
            continue;

        *separator = '\0';

        char *key = ds_trim(line);
        char *value = ds_trim(separator + 1);

        if (!*key || !*value)
            continue;

        if (!ds_is_renderer_env_key(key)) {
            ds_warn("[Wayland] ignored unsupported renderer variable: %s",
                    key);
            continue;
        }

        if (ds_set_renderer_env(key, value) < 0) {
            ds_warn("[Wayland] failed to set %s: %s",
                    key, strerror(errno));
            continue;
        }

        ds_log("[Wayland] renderer environment applied: %s=%s",
               key, value);

        applied++;
    }

    ds_log("[Wayland] renderer environment loaded: %d variable(s)",
           applied);

    return applied;
}

int ds_setup_wayland_socket(void) {
  const char *runtime_src = DS_APP_SRC;
  const char *runtime_dst = DS_APP_DST;
  struct stat st;

  /*
   * Context: Expose the complete Android app-private runtime directory.
   *
   * This function runs before pivot_root(), while the original Android
   * root is still accessible.
   */
  if (stat(runtime_src, &st) < 0 || !S_ISDIR(st.st_mode)) {
    ds_warn("[Wayland] Android runtime directory unavailable: %s",
            runtime_src);
  } else if (mkdir_p(runtime_dst, 0700) < 0) {
    ds_warn("[Wayland] failed to create runtime mountpoint %s: %s",
            runtime_dst, strerror(errno));
  } else if (mount(runtime_src, runtime_dst, NULL, MS_BIND, NULL) < 0) {
    ds_warn("[Wayland] failed to expose Android runtime directory: %s",
            strerror(errno));
  } else {
    ds_log("[Wayland] runtime directory exposed: %s -> /%s",
           runtime_src, runtime_dst);
  }

  /* Verify that the compositor socket exists and is a Unix socket. */
  if (stat(DS_WL_SRC_SOCKET, &st) != 0 || !S_ISSOCK(st.st_mode)) {
    ds_warn("[Wayland] compositor socket unavailable at %s",
            DS_WL_SRC_SOCKET);
    ds_warn("[Wayland] Is the Wayland compositor running in the Droidspaces app?");
    return -1;
  }

  /*
   * Context note:
   * The socket inode belongs to the Android compositor.
   * Do not chown it to container UID 0 or 1000 because those IDs
   * do not necessarily correspond to Android host IDs.
   *
   * Grant read/write permission through mode bits so both root and
   * regular container users can connect to the Wayland socket.
   */
  if ((st.st_mode & 0777) != 0666) {
    if (chmod(DS_WL_SRC_SOCKET, 0666) < 0) {
      ds_warn("[Wayland] failed to set socket permissions to 0666: %s",
              strerror(errno));
      return -1;
    }

    ds_log("[Wayland] socket permissions updated to 0666");
  }

  if (mkdir_p("run/wayland", 0777) < 0) {
      ds_warn("[Wayland] failed to create /run/wayland: %s",
              strerror(errno));
  return -1;
  }

  /*
   * Stage the socket into the container.
   * Ownership is intentionally not forced to UID 0.
   */
  if (ds_bind_mount_socket(DS_WL_SRC_SOCKET,
                          DS_WL_CONTAINER_SOCKET,
                          0, "Wayland") < 0)
  return -1;

  ds_log("[Wayland] socket staged: %s -> %s",
         DS_WL_SRC_SOCKET, DS_WL_CONTAINER_SOCKET);

  /*
   * Context note:
   * /run/wayland is shared by root and regular container users.
   * Allow traversal and file creation for both UID 0 and UID 1000.
   */
  if (chmod("run/wayland", 0777) < 0) {
    ds_warn("[Wayland] failed to chmod /run/wayland to 0777: %s",
            strerror(errno));
  } else {
    struct stat runtime_st;
    if (stat("run/wayland", &runtime_st) == 0) {
      ds_log("[Wayland] socket directory permissions: %04o uid=%d gid=%d",
             runtime_st.st_mode & 07777,
             (int)runtime_st.st_uid,
             (int)runtime_st.st_gid);
    }
  }

  /*
   * Context:
   * Keep the existing Wayland defaults intact.
   * Renderer preferences selectively override only the keys
   * explicitly present in Android SharedPreferences.
   */
  setenv("QT_QPA_PLATFORM", "wayland", 1);
  setenv("XDG_SESSION_TYPE", "wayland", 1);
  setenv("WAYLAND_DISPLAY", "/run/wayland/wayland-trierarch", 1);
  setenv("KWIN_COMPOSE", "Q", 1);
  setenv("KWIN_OPENGL_INTERFACE", "egl", 1);
  setenv("WLR_BACKENDS", "wayland", 1);
  /*
   * Load Android renderer preferences after default environment.
   * Failure is non-fatal: existing Wayland defaults remain active.
   */
  ds_load_renderer_environment();
  if (ds_setup_virgl_payload() < 0) {
    ds_warn("[Wayland][VirGL] required payload deployment failed");
    return -1;
  }

  ds_log("[Wayland] WAYLAND_DISPLAY=/run/wayland/wayland-trierarch");

  return 0;
}
