
package com.droidspaces.app.wayland

import android.content.Context
import android.util.Log
import android.system.Os
import java.io.File
import java.io.FileOutputStream

/**
 * Context:
 * Android-side VirGL host process controller.
 *
 * Responsibilities:
 * 1. Extract VirGL payload from APK assets.
 * 2. Execute virgl_test_server_android through Android linker64.
 * 3. Keep the server process alive and supervise its lifecycle.
 * 4. Expose the runtime directory containing Unix sockets to wayland.c.
 *
 * IMPORTANT:
 * The VirGL binary is executed on Android host, NOT inside Debian.
 */
object VirglHostController {

    private const val TAG = "VirglHostController"

    private const val ASSET_ROOT = "virgl/arm64-v8a"

    private const val LINKER64 =
        "/apex/com.android.runtime/bin/linker64"

    private const val SERVER_BINARY =
        "bin/virgl_test_server_android"

    private const val SOCKET_NAME = "tvgd.sock"
    // CONTEXT NOTE:
    // Main vtest listener lives in wayland/runtime.
    // present.sock and release.sock remain in virgl-run.
    private const val VTEST_RUNTIME_RELATIVE = "wayland/runtime"

    private const val START_TIMEOUT_MS = 5000L

    private const val STOP_TIMEOUT_MS = 1500L

    private val angleLibraries = listOf(
        "libEGL_angle.so",
        "libGLESv1_CM_angle.so",
        "libGLESv2_angle.so",
        "libfeature_support_angle.so"
    )

    data class HostRuntime(
        val payload: File,
        val runtime: File
    )

    @Volatile
    private var serverProcess: Process? = null

    @Volatile
    private var activeRuntime: HostRuntime? = null
    /**
     * CONTEXT NOTE:
     * Memeriksa apakah proses host VirGL masih hidup.
     * Digunakan FloatingSettingWayland untuk menghindari
     * menghentikan server lama ketika restart gagal.
     */
    @JvmStatic
    @Synchronized
    fun isRunning(): Boolean {
        val process = serverProcess ?: return false
        return isProcessAlive(process)
    }

    /**
     * Existing entry point:
     * Prepares payload without starting the host process.
     */
    @JvmStatic
    @Synchronized
    fun prepareVirglPayload(context: Context): HostRuntime {
        return prepare(context)
    }

    /**
     * Extracts VirGL payload and prepares runtime directory.
     */
    @Synchronized
    fun prepare(context: Context): HostRuntime {
        val appContext = context.applicationContext

        val payload = File(appContext.filesDir, "virgl")
        extractPayload(appContext, payload)

        val runtime = File(appContext.filesDir, "virgl-run")
            .apply { mkdirs() }

        check(runtime.isDirectory) {
            "Unable to create the VirGL runtime directory"
        }

        // CONTEXT NOTE:
        // The primary vtest socket has its own runtime directory.
        // Do not merge it with virgl-run because present.sock and
        // release.sock are maintained in virgl-run.
        val vtestRuntime = File(appContext.filesDir, VTEST_RUNTIME_RELATIVE)
            .apply { mkdirs() }

        check(vtestRuntime.isDirectory) {
            "Unable to create the VirGL vtest runtime directory"
        }

        android.system.Os.chmod(vtestRuntime.absolutePath, 0x1FF) // 0777

        return HostRuntime(
            payload = payload,
            runtime = runtime
        )
    }

    /**
     * CONTEXT NOTE:
     * Executes the Android VirGL server directly through linker64.
     *
     * --no-fork:
     * Keeps the server attached to this Process instance so stop()
     * can supervise and terminate it.
     *
     * Do not add --no-virgl here:
     * That option was used only for the earlier socket-creation test.
     */
    @JvmStatic
    @Synchronized
    fun start(context: Context): HostRuntime {
        serverProcess?.let { running ->
            if (isProcessAlive(running)) {
                val existing = activeRuntime
                if (existing != null) {
                    Log.i(TAG, "VirGL host already running")
                    return existing
                }

                stopInternal()
            }
        }

        val host = prepare(context)

        val linker = File(LINKER64)
        check(linker.isFile) {
            "Android linker64 not found: $LINKER64"
        }

        val binary = File(host.payload, SERVER_BINARY)
        check(binary.isFile) {
            "VirGL server binary not found: ${binary.absolutePath}"
        }

        // The linker opens the ELF itself; it is not directly exec'd.
        binary.setReadable(true, true)
        binary.setExecutable(true, true)

        // CONTEXT NOTE:
        // Bersihkan seluruh Unix socket lama milik runtime VirGL
        // sebelum server baru membuat listener.
        // File log dan file non-socket tetap dipertahankan.
        removeStaleSockets(host.runtime)

        val vtestRuntime = File(
           context.applicationContext.filesDir,
           VTEST_RUNTIME_RELATIVE
        )

        val socket = File(vtestRuntime, SOCKET_NAME)

         // Remove only a stale Unix socket, never a regular file.
        removeStaleSocket(socket)
        val logFile = File(host.runtime, "virgl-host.log")

        val libraryPaths = listOf(
            File(host.payload, "lib").absolutePath,
            File(host.payload, "angle/vulkan").absolutePath,
            context.applicationInfo.nativeLibraryDir
        )

        val builder = ProcessBuilder(
            linker.absolutePath,
            binary.absolutePath,
            "--no-fork",
            "--socket-path",
            socket.absolutePath
        )

        builder.directory(host.payload)

        // Keep inherited Android environment and add the payload library paths.
        builder.environment().apply {
            val inherited = get("LD_LIBRARY_PATH").orEmpty()

            put(
                "LD_LIBRARY_PATH",
                (libraryPaths + inherited)
                    .filter { it.isNotBlank() }
                    .joinToString(File.pathSeparator)
            )
        }

        builder.redirectErrorStream(true)
        builder.redirectOutput(logFile)

        Log.i(TAG, "Starting Android VirGL host")
        Log.i(TAG, "Binary: ${binary.absolutePath}")
        Log.i(TAG, "Socket: ${socket.absolutePath}")
        Log.i(TAG, "Library paths: ${libraryPaths.joinToString()}")

        val process = try {
            builder.start()
        } catch (e: Exception) {
            Log.e(TAG, "Unable to launch VirGL host", e)
            throw IllegalStateException(
                "Unable to launch VirGL host: ${e.message}",
                e
            )
        }

        serverProcess = process
        activeRuntime = host

        val deadline = System.currentTimeMillis() + START_TIMEOUT_MS

        while (System.currentTimeMillis() < deadline) {

            // CONTEXT NOTE:
            // Wait for an actual Unix socket, not merely a filesystem entry.
            if (isUnixSocket(socket)) {
                try {
                     // Allow root and regular guest users to connect.
                     android.system.Os.chmod(socket.absolutePath, 0x1B6) // 0666

                     val stat = android.system.Os.lstat(socket.absolutePath)

                      check(
                            (stat.st_mode and android.system.OsConstants.S_IFMT) ==
                                 android.system.OsConstants.S_IFSOCK
                            ) {
                                 "VirGL vtest endpoint changed during startup"
                     }

                     check((stat.st_mode and 0x1FF) == 0x1B6) {
                          "VirGL vtest socket permission is not 0666"
                     }

                     Log.i(
                         TAG,
                            "VirGL vtest listener ready: " +
                            "path=${socket.absolutePath}, " +
                            "mode=${stat.st_mode and 0x1FF}, " +
                            "uid=${stat.st_uid}, gid=${stat.st_gid}"
                     )

                     return host

                 } catch (e: Exception) {
                     Log.e(TAG, "Unable to prepare VirGL vtest socket", e)
                     stopInternal()
                     throw IllegalStateException(
                         "Unable to prepare VirGL vtest socket: ${e.message}",
                         e
                     )
                 }
            }

            if (!isProcessAlive(process)) {
                val exitCode = getExitCode(process)

                serverProcess = null
                activeRuntime = null

                Log.e(
                    TAG,
                    "VirGL host exited: code=$exitCode, log=${logFile.absolutePath}"
                )

                 throw IllegalStateException(
                     "VirGL host exited before socket creation. " +
                         "Exit code=$exitCode. Log: ${logFile.absolutePath}"
                 )
             }

             Thread.sleep(100)
        }

        stopInternal()

        throw IllegalStateException(
            "Timed out waiting for VirGL socket: ${socket.absolutePath}. " +
                "Check ${logFile.absolutePath}"
        )
    }
    /**
     * CONTEXT NOTE:
     * Menghapus hanya Unix socket stale milik VirGL.
     * Menggunakan lstat() agar symbolic link tidak diikuti.
     */
    @Synchronized
    private fun removeStaleSockets(runtime: File) {
        if (!runtime.isDirectory) {
            Log.w(TAG, "VirGL runtime directory unavailable: ${runtime.absolutePath}")
            return
        }

        val socketNames = listOf(
            SOCKET_NAME,
            "present.sock",
            "release.sock"
        )

        socketNames.forEach { name ->
            val socket = File(runtime, name)

            try {
                val stat = android.system.Os.lstat(socket.absolutePath)
                val fileType = stat.st_mode and android.system.OsConstants.S_IFMT

                if (fileType != android.system.OsConstants.S_IFSOCK) {
                    Log.w(TAG, "Preserving non-socket entry: ${socket.absolutePath}")
                    return@forEach
                }

                android.system.Os.remove(socket.absolutePath)

                Log.i(TAG, "Removed stale socket: ${socket.absolutePath}")
            } catch (e: android.system.ErrnoException) {
                if (e.errno != android.system.OsConstants.ENOENT) {
                    Log.e(TAG, "Unable to remove socket: ${socket.absolutePath}", e)
                }
            }
        }
    }

    /**
     * Stops the Android-side VirGL host process.
     */
    @JvmStatic
    @Synchronized
    fun stop() {
        stopInternal()
    }

    private fun stopInternal() {
        val process = serverProcess

        serverProcess = null
        activeRuntime = null

        if (process == null) {
            Log.i(TAG, "No VirGL host process to stop")
            return
        }

        if (!isProcessAlive(process)) {
            Log.i(TAG, "VirGL host already exited")
            return
        }

        Log.i(TAG, "Stopping VirGL host")

        process.destroy()

        try {
            if (!process.waitFor(STOP_TIMEOUT_MS, java.util.concurrent.TimeUnit.MILLISECONDS)) {
                Log.w(TAG, "VirGL host did not stop gracefully; forcing termination")
                process.destroyForcibly()
                process.waitFor()
            }
        } catch (e: InterruptedException) {
            Thread.currentThread().interrupt()
            process.destroyForcibly()
            Log.w(TAG, "Interrupted while stopping VirGL host", e)
        }
    }

    private fun isProcessAlive(process: Process): Boolean {
        return try {
            process.exitValue()
            false
        } catch (_: IllegalThreadStateException) {
            true
        }
    }

    private fun getExitCode(process: Process): Int? {
        return try {
            process.exitValue()
        } catch (_: IllegalThreadStateException) {
            null
        }
    }

    private fun extractPayload(
        context: Context,
        payload: File
    ) {
        copyAsset(
            context,
            "$ASSET_ROOT/virgl_test_server_android",
            File(payload, "bin/virgl_test_server_android")
        )

        copyAsset(
            context,
            "$ASSET_ROOT/virgl_render_server",
            File(payload, "bin/virgl_render_server")
        )

        copyAsset(
            context,
            "$ASSET_ROOT/libvirglrenderer.so",
            File(payload, "lib/libvirglrenderer.so")
        )

        copyAsset(
            context,
            "$ASSET_ROOT/libepoxy.so",
            File(payload, "lib/libepoxy.so")
        )

        angleLibraries.forEach { library ->
            copyAsset(
                context,
                "$ASSET_ROOT/angle/vulkan/$library",
                File(payload, "angle/vulkan/$library")
            )
        }
    }

    private fun copyAsset(
        context: Context,
        assetPath: String,
        destination: File
    ) {
        destination.parentFile?.mkdirs()

        context.assets.open(assetPath).use { input ->
            FileOutputStream(destination).use { output ->
                input.copyTo(output)
            }
        }
    }

    private fun removeStaleSocket(socket: File) {
        try {
            val stat = android.system.Os.lstat(socket.absolutePath)
            val type = stat.st_mode and android.system.OsConstants.S_IFMT
 
            if (type != android.system.OsConstants.S_IFSOCK) {
                Log.w(
                    TAG,
                    "Preserving non-socket vtest entry: ${socket.absolutePath}"
                )
                return
            }

            android.system.Os.remove(socket.absolutePath)

            Log.i(TAG, "Removed stale vtest socket: ${socket.absolutePath}")
        } catch (e: android.system.ErrnoException) {
            if (e.errno != android.system.OsConstants.ENOENT) {
                Log.e(
                    TAG,
                    "Unable to remove stale vtest socket: ${socket.absolutePath}",
                    e
                )
             }
        }
    }

    /**
     * CONTEXT NOTE:
     * File.exists() alone does not establish that the server
     * created a Unix domain socket.
     */
    private fun isUnixSocket(socket: File): Boolean {
        return try {
            val stat = android.system.Os.lstat(socket.absolutePath)

            (stat.st_mode and android.system.OsConstants.S_IFMT) ==
                android.system.OsConstants.S_IFSOCK
        } catch (_: android.system.ErrnoException) {
            false
        }
    }
}
