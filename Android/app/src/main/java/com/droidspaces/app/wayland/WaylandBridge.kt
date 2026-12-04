package com.droidspaces.app.wayland

import androidx.compose.runtime.mutableStateOf
import android.content.Context
import android.view.Surface
import java.io.File

object WaylandBridge {
    const val AXIS_SOURCE_WHEEL = 0
    const val AXIS_SOURCE_FINGER = 1
    const val BUFFER_SHM = "shm"
    const val BUFFER_DMABUF = "dmabuf"

    init {
        System.loadLibrary("wayland-server")
        System.loadLibrary("ffi")
        System.loadLibrary("trierarch-wayland-host")
    }

    /** Buffer path the running server was started with, or null when stopped. */
    private var activeBufferMode: String? = null
    
    /** True when the compositor is running. Observed by Compose directly. */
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
    // Context note:
    // Wayland compositor lifecycle terpisah dari Android Surface lifecycle.
    // Activity background / SurfaceDestroyed tidak boleh memanggil nativeStop().

    fun start(
        context: Context,
        bufferMode: String,
        desktopScalePercent: Int
    ) {
       if (!isAvailable) return

       // Idempotent: jangan membuat compositor kedua.
       if (isRunning) {
           lastSurface?.takeIf { it.isValid }?.let {
               nativeAttachSurface(it)
           }
           return
       }

       val runtime = File(context.filesDir, "wayland/runtime").apply {
           mkdirs()
       }.absolutePath

       val mode = when (bufferMode.lowercase()) {
           BUFFER_DMABUF -> BUFFER_DMABUF
           else -> BUFFER_SHM
       }

       nativeStart(runtime, mode, desktopScalePercent)

       activeBufferMode = mode
       isRunning = true

       // Surface dapat sudah tersedia sebelum compositor dimulai.
       lastSurface?.takeIf { it.isValid }?.let {
           nativeAttachSurface(it)
       }
   }

   /**
    * Memasang atau mengganti renderer.
    *
    * Tidak membuat ulang compositor dan tidak menghentikan dispatcher.
    */
   fun attachSurface(surface: Surface) {
       if (!surface.isValid) return

       lastSurface = surface

       if (isRunning) {
           nativeAttachSurface(surface)
       }
   }

   /**
    * Melepas renderer ketika SurfaceDestroyed.
    *
    * Penting:
    * - Kirim null ke native agar renderer dan ANativeWindow dilepas.
    * - Jangan panggil nativeStop().
    * - Jangan menghentikan dispatcher.
    * - Jangan detach Surface baru akibat callback Surface lama.
    */
   fun detachSurface(surface: Surface) {
       if (lastSurface !== surface) return

       if (isRunning) {
           nativeAttachSurface(null)
       }

       lastSurface = null
   }

   /**
    * Memastikan compositor aktif dan Surface terpasang kembali.
    *
    * Ini bukan full restart. Tidak memutus koneksi Wayland clients.
    */
   fun restart(
       context: Context,
       bufferMode: String,
       desktopScalePercent: Int
   ) {
       if (!isAvailable) return

       if (!isRunning) {
           start(context, bufferMode, desktopScalePercent)
           return
       }

       lastSurface?.takeIf { it.isValid }?.let {
           nativeAttachSurface(it)
       }
   }

   /**
    * Full shutdown.
    *
    * Hanya untuk penghentian compositor secara eksplisit,
    * bukan untuk Activity.onPause(), onStop(), atau SurfaceDestroyed.
    */
   fun stop() {
       if (!isRunning) return

       nativeStop()

       isRunning = false
       activeBufferMode = null
   }

   /**
    * Pastikan compositor aktif tanpa menghancurkan sesi yang berjalan.
    */
   fun ensureStarted(
       context: Context,
       bufferMode: String,
       desktopScalePercent: Int
   ) {
       if (!isRunning) {
           start(context, bufferMode, desktopScalePercent)
       }
   }

   /**
    * Nama lama dipertahankan agar pemanggil lama tidak perlu langsung diubah.
    * Tidak melakukan nativeStop() + nativeStart().
    */
   fun ensureRestarted(
       context: Context,
       bufferMode: String,
       desktopScalePercent: Int
   ) {
       restart(context, bufferMode, desktopScalePercent)
   }

    @JvmStatic
    fun attachSurface(surface: Surface) {
        lastSurface = surface
        nativeAttachSurface(surface)
    }

    /** Forget a Surface that is no longer valid, without touching the host. */
    @JvmStatic
    fun detachSurface(surface: Surface) {
        if (lastSurface === surface) lastSurface = null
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
