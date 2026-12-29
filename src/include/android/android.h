/*
 * Droidspaces v7 - High-performance Container Runtime
 *
 * Copyright (C) 2026 ravindu644 <droidcasts@protonmail.com>
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#ifndef DS_ANDROID_ANDROID_H
#define DS_ANDROID_ANDROID_H


/* Wayland compositor paths (Android only — compositor runs inside Droidspaces app) */
/* Host-side socket created by libwayland-compositor.so in the app's data dir.
 * The droidspaces binary bind-mounts it into the container's /run/user/0. */
#define DS_APP_SRC      "/data/data/com.droidspaces.app/files"
#define DS_APP_DST  "mnt/Droidspaces/files"
#define DS_WL_APP_SRC DS_APP_SRC "/wayland/runtime"
#define DS_WL_APP_DST  "run/wayland/runtime"
#define DS_WL_SRC_SOCKET DS_WL_APP_SRC "/wayland-trierarch"
/* Staged under /run/wayland - immune to user-runtime-dir@0 overmounts */
#define DS_WL_CONTAINER_SOCKET  "run/wayland/wayland-trierarch"

/* android.c */
void android_optimizations(int enable);
void android_remount_data_suid(void);
int android_setup_storage(const char *rootfs_path);

/* anland/anland.c */
int ds_anland_daemon_start(struct ds_config *cfg);
void ds_anland_daemon_stop(struct ds_config *cfg);
int ds_setup_anland_socket(struct ds_config *cfg);
void ds_anland_load_sock(struct ds_config *cfg);

/* ---------------------------------------------------------------------------
 * wayland.c
 *
 * No daemon to start/stop: the Wayland compositor runs inside the Droidspaces
 * Android app as libwayland-compositor.so.  The backend's job is purely to
 * bridge the socket that the app-side compositor creates into the container.
 * ---------------------------------------------------------------------------*/

int ds_setup_wayland_socket(void);
int ds_start_dmabuf_device_report(void);
int ds_setup_wayland_ime(void);
void ds_wayland_env_restore(struct ds_config *cfg);
void ds_wayland_env_save(FILE *f, struct ds_config *cfg);
int ds_setup_session(void);
int ds_cleanup_session(void);
int check_wayland_needs(void);
int ds_setup_pipewire_socket(void);
int ds_pipewire_env_restore(void);
void ds_pipewire_env_save(FILE *f);
/* zygone.c. Zygone's own paths: ZG_DIR "/lock" in its src/session/session.c
 * and its src/include/guest_files.h. */
#define DS_ZYGONE_BIN "/data/local/zygone/bin/zygone"
#define DS_ZYGONE_LOCK "/data/local/zygone/lock"
#define DS_ZYGONE_HOST_DIR "/data/local/zygone/guest"
#define DS_ZYGONE_GUEST_DIR "/run/zygone"
int ds_zygone_installed(void);
int ds_zygone_ready(void);
void ds_zygone_resolve(struct ds_config *cfg);
void ds_zygone_add_bind(struct ds_config *cfg);

/* firmware.c */
void firmware_path_add(const char *fw_path);
void firmware_path_remove(const char *fw_path);

/* helpers.c */
void ds_android_helpers_sync(struct ds_config *cfg);

/* socket.c */
int ds_bind_mount_socket(const char *src, const char *dst, uid_t uid,
                         const char *label);

/* spawn.c */
/* Daemon lifecycle helpers */
typedef void (*ds_child_fn)(int ready_fd, void *user_data);
pid_t ds_daemon_read_pid(const char *filename);
void ds_daemon_write_pid(const char *filename, pid_t pid);
void ds_daemon_remove_pid(const char *filename);
void ds_daemon_stop(pid_t *cached_pid, const char *pidfile,
                    const char *sock_path, const char *tag);

/* Common preamble for a forked long-lived daemon child:
 * ignore terminal-disconnect signals so it outlives the launching session and
 * protect it from the OOM killer.  Must run while still root. */
void ds_daemon_child_preamble(void);
pid_t ds_spawn_daemon(ds_child_fn child_fn, void *user_data,
                      const char *log_file, const char *tag, const char *label);

#endif /* DS_ANDROID_ANDROID_H */
