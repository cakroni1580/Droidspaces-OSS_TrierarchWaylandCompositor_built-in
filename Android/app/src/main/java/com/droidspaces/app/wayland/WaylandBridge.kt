package com.droidspaces.app.wayland

import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.setValue
import android.content.Context
import android.view.Surface
import java.io.File

object WaylandBridge {
    const val AXIS_SOURCE_WHEEL = 0
    const val AXIS_SOURCE_FINGER = 1
    const val BUFFER_SHM = "shm"
    const val BUFFER_DMABUF = "dmabuf"
    // Context aplikasi, tidak menyimpan referensi Activity.
    private lateinit var appContext: Context

    init {
        System.loadLibrary("wayland-server")
        System.loadLibrary("ffi")
        System.loadLibrary("trierarch-wayland-host")
        System.loadLibrary("wayland-compositor")
    }

    /** Buffer path the running server was started with, or null when stopped. */
    var activeBufferMode: String? = null

   // CONTEXT NOTE:
   // Persistent runtime settings untuk FloatingSettingWayland.
   // Dipisahkan dari preference posisi floating orb.
    private const val SETTINGS_PREFS = "wayland_runtime_settings"
    private const val KEY_BUFFER_MODE = "buffer_mode"
    private const val KEY_DESKTOP_SCALE = "desktop_scale_percent"

    @JvmStatic
    fun savedBufferMode(context: Context): String {
        val prefs = context.applicationContext.getSharedPreferences(
            SETTINGS_PREFS,
            Context.MODE_PRIVATE
        )

         return prefs.getString(KEY_BUFFER_MODE, BUFFER_DMABUF)
             ?.takeIf { it == BUFFER_SHM || it == BUFFER_DMABUF }
             ?: BUFFER_DMABUF
     }

     @JvmStatic
     fun savedDesktopScale(context: Context): Int {
         val prefs = context.applicationContext.getSharedPreferences(
             SETTINGS_PREFS,
             Context.MODE_PRIVATE
         )

         return prefs.getInt(KEY_DESKTOP_SCALE, 100)
             .coerceIn(100, 250)
     }

     /**
      * Restart native Wayland server with new runtime configuration.
      *
      * CONTEXT NOTE:
      * Buffer mode dan desktop scale diterapkan saat nativeStart().
      * Surface lama dipasang kembali melalui lastSurface setelah start berhasil.
      */
     @JvmStatic
     fun restart(
         context: Context,
         bufferMode: String,
         desktopScalePercent: Int,
     ): Boolean {
         val app = context.applicationContext
         val mode = if (bufferMode == BUFFER_SHM) {
             BUFFER_SHM
         } else {
             BUFFER_DMABUF
         }
         val scale = desktopScalePercent.coerceIn(100, 250)
         android.util.Log.i(
             "TrierarchWayland",
             "Restart requested: buffer=$mode scale=$scale%"
         )

         if (isRunning || activeBufferMode != null) {
             stop()
         }

         val started = start(
             context = app,
             bufferMode = mode,
             desktopScalePercent = scale,
         )

         if (started) {
             app.getSharedPreferences(SETTINGS_PREFS, Context.MODE_PRIVATE)
                 .edit()
                 .putString(KEY_BUFFER_MODE, mode)
                 .putInt(KEY_DESKTOP_SCALE, scale)
                 .apply()

             // CONTEXT NOTE:
             // Perubahan buffer harus memperbarui renderer_environment
             // setelah buffer_mode terbaru tersimpan.
             RendererSettingWayland.syncRendererEnvironment(app)

             android.util.Log.i(
                 "TrierarchWayland",
                 "Runtime settings applied: buffer=$mode scale=$scale%"
             )
         } else {
             android.util.Log.e(
                 "TrierarchWayland",
                 "Runtime settings restart failed: buffer=$mode scale=$scale%"
             )
         }

         return started
     }

    /**
     * Native compositor state in the current process.
     *
     * CONTEXT NOTE:
     * WaylandBridge runs inside the :wayland process.
     *
     * Main process must obtain compositor state through
     * WaylandServiceConnection / Messenger IPC.
     *
     * This state is not shared across Android processes.
     */
    var isRunning by mutableStateOf(false)
        private set

    /**
     * Last Android Surface handed to the host.
     *
     * The host server and the SurfaceView start asynchronously; the Surface is
     * often attached before nativeStart creates the server. Re-attaching after
     * a successful start closes that window and guarantees the renderer is
     * created even when the pending-window command is missed.
     */
    @Volatile
    private var lastSurface: Surface? = null

    @JvmStatic
    fun start(context: Context, bufferMode: String, desktopScalePercent: Int): Boolean {
        val processName = if (
            android.os.Build.VERSION.SDK_INT >=
            android.os.Build.VERSION_CODES.P
        ) {
            android.app.Application.getProcessName()
        } else {
            runCatching {
                File("/proc/self/cmdline")
                    .readText()
                    .substringBefore('\u0000')
                    .trim()
            }.getOrDefault("")
        }

        val expectedProcess = "${context.packageName}:wayland"

        if (processName != expectedProcess) {
            android.util.Log.e(
                "TrierarchWayland",
                "Refusing native start: " +
                    "process=$processName expected=$expectedProcess"
            )

            return false
        }
        // Simpan application context agar aman dari Activity lifecycle.
        appContext = context.applicationContext
        val runtime = File(context.filesDir, "wayland/runtime")
        check(runtime.isDirectory || runtime.mkdirs()) { "Unable to create Wayland runtime directory" }
        // CONTEXT NOTE:
        // Install only the two executables required by Droidspaces.
        // Session supervisors are intentionally excluded.
        val imeBridge = WaylandImeBridgeRuntime.executable(appContext)
        val dmabufReport = WaylandImeBridgeRuntime.dmabufDeviceReport(appContext)

        check(imeBridge.isFile && imeBridge.canExecute()) {
             "IME bridge unavailable: ${imeBridge.absolutePath}"
        }

        check(dmabufReport.isFile && dmabufReport.canExecute()) {
             "DMA-BUF report unavailable: ${dmabufReport.absolutePath}"
        }

         android.util.Log.i(
             "TrierarchWayland",
             "Runtime ready: IME=${imeBridge.absolutePath}, DMA-BUF=${dmabufReport.absolutePath}",
        )
         
        val mode = if (bufferMode == BUFFER_SHM) BUFFER_SHM else BUFFER_DMABUF
        // The server owns the linux-dmabuf global for its whole lifetime and
        // cannot switch buffer paths without disconnecting every client.
        // Refuse a conflicting session instead of silently tearing down the
        // display of one that is already running; closing the last Wayland
        // session stops the host, so switching modes afterwards works.
        if (activeBufferMode != null && activeBufferMode != mode) {
            android.util.Log.w(
                "DroidspacesWayland",
                "refusing to start Wayland host: running buffer mode $activeBufferMode, requested $mode",
            )
            return false
        }
        if (isRunning && activeBufferMode == mode) {
            android.util.Log.i(
                "TrierarchWayland",
                "Wayland and PipeWire host already running"
            )
            return true
       }

       val started = try {
            PipeWireHostController.start(appContext)

            nativeStart(
                runtime.absolutePath,
                mode,
                desktopScalePercent
            )
         } catch (e: Exception) {
             android.util.Log.e(
                 "TrierarchWayland",
                 "Host startup failed",
                 e
            )
            false
        }

        if (!started) {
             PipeWireHostController.stop()
        }

        activeBufferMode = if (started) mode else null
        if (started) {
            lastSurface?.takeIf { it.isValid }?.let { nativeAttachSurface(it) }
        }
        isRunning = started
        return started
    }

    @JvmStatic
    fun stop() {

        android.util.Log.i(
            "TrierarchWayland",
            "Stopping native Wayland compositor"
        )

        nativeStop()

        // CONTEXT NOTE:
        // PipeWire dikelola Kotlin, bukan JNI compositor.
        PipeWireHostController.stop()

        activeBufferMode = null
        isRunning = false

        android.util.Log.i(
            "TrierarchWayland",
            "Wayland compositor and PipeWire host stopped"
        )
    }

    @JvmStatic
    fun attachSurface(surface: Surface) {
        lastSurface = surface
        nativeAttachSurface(surface)
    }

    /** Forget a Surface that is no longer valid, without touching the host. */
    @JvmStatic
    fun detachSurface(surface: Surface) {
        // Hanya Surface yang masih aktif boleh meminta native detach.
        // Callback Surface lama tidak boleh melepas Surface penggantinya.
        if (lastSurface === surface) {
            lastSurface = null
            nativeAttachSurface(null)
        }
    }

    @JvmStatic
    fun setOutputSize(width: Int, height: Int) {
        if (width > 0 && height > 0) nativeSetOutputSize(width, height)
    }

    @JvmStatic fun movePointerAbsolute(x: Float, y: Float, timeMillis: Int) =
        nativeMovePointerAbsolute(x, y, timeMillis)

    @JvmStatic fun movePointerRelative(deltaX: Float, deltaY: Float, timeMillis: Int) =
        nativeMovePointerRelative(deltaX, deltaY, timeMillis)

    @JvmStatic fun setPointerButton(button: Int, pressed: Boolean, timeMillis: Int) =
        nativeSetPointerButton(button, pressed, timeMillis)

    @JvmStatic fun scrollPointer(deltaX: Float, deltaY: Float, source: Int, timeMillis: Int) =
        nativeScrollPointer(deltaX, deltaY, source, timeMillis)

    @JvmStatic fun resetPointer(timeMillis: Int) = nativeResetPointer(timeMillis)

    @JvmStatic fun setKeyboardKey(
        keyCode: Int,
        scanCode: Int,
        pressed: Boolean,
        timeMillis: Int,
    ): Boolean = nativeSetKeyboardKey(keyCode, scanCode, pressed, timeMillis)

    /** Sends a raw Linux evdev key, used by the root input reader. */
    @JvmStatic fun setKeyboardEvdevKey(
        evdevKey: Int,
        pressed: Boolean,
        timeMillis: Int,
    ): Boolean = nativeSetKeyboardEvdevKey(evdevKey, pressed, timeMillis)

    @JvmStatic fun setCursorVisible(visible: Boolean) = nativeSetCursorVisible(visible)

    /** Configure the production host Vulkan presenter. */
    @JvmStatic fun configureVulkan(
        adrenotoolsLibrary: String,
        driverDir: String,
        hookDir: String,
        tmpDir: String,
    ) = nativeConfigureVulkanProbe(adrenotoolsLibrary, driverDir, hookDir, tmpDir)

    /** Configure a one-shot import probe for the first real Wayland dma-buf. */
    @JvmStatic fun configureVulkanProbe(
        adrenotoolsLibrary: String,
        driverDir: String,
        hookDir: String,
        tmpDir: String,
    ) = nativeConfigureVulkanProbe(adrenotoolsLibrary, driverDir, hookDir, tmpDir)

    /** Development-only Vulkan presenter smoke test. */
    @JvmStatic fun vulkanSelfTest(
        surface: Surface,
        adrenotoolsLibrary: String,
        driverDir: String,
        hookDir: String,
        tmpDir: String,
    ): Boolean = nativeVulkanSelfTest(surface, adrenotoolsLibrary, driverDir, hookDir, tmpDir)


    private external fun nativeStart(
        runtimeDirectory: String,
        bufferMode: String,
        desktopScalePercent: Int,
    ): Boolean
    private external fun nativeStop()
    private external fun nativeStopPipeWireHost()
    private external fun nativeAttachSurface(surface: Surface?)
    private external fun nativeSetOutputSize(width: Int, height: Int)
    private external fun nativeMovePointerAbsolute(x: Float, y: Float, timeMillis: Int)
    private external fun nativeMovePointerRelative(deltaX: Float, deltaY: Float, timeMillis: Int)
    private external fun nativeSetPointerButton(button: Int, pressed: Boolean, timeMillis: Int)
    private external fun nativeScrollPointer(deltaX: Float, deltaY: Float, source: Int, timeMillis: Int)
    private external fun nativeResetPointer(timeMillis: Int)
    private external fun nativeSetKeyboardKey(
        keyCode: Int,
        scanCode: Int,
        pressed: Boolean,
        timeMillis: Int,
    ): Boolean

    private external fun nativeSetKeyboardEvdevKey(
        evdevKey: Int,
        pressed: Boolean,
        timeMillis: Int,
    ): Boolean
    private external fun nativeSetCursorVisible(visible: Boolean)

    private external fun nativeConfigureVulkanProbe(
        adrenotoolsLibrary: String,
        driverDir: String,
        hookDir: String,
        tmpDir: String,
    )

    private external fun nativeVulkanSelfTest(
        surface: Surface,
        adrenotoolsLibrary: String,
        driverDir: String,
        hookDir: String,
        tmpDir: String,
    ): Boolean
}
