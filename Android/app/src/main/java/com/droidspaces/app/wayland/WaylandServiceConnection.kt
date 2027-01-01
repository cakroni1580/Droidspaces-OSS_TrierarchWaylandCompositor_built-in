package com.droidspaces.app.wayland

import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.RemoteException
import android.util.Log
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue

object WaylandServiceConnection {

    private const val TAG = "WaylandConnection"

    // CONTEXT NOTE:
    // Kontrak runtime settings antara main process dan :wayland.
    // Jangan mengakses WaylandBridge dari main process karena
    // object tersebut melakukan System.loadLibrary() saat inisialisasi.

    const val BUFFER_SHM = "shm"
    const val BUFFER_DMABUF = "dmabuf"

    // Harus identik dengan preference milik WaylandBridge.
    private const val SETTINGS_PREFS = "wayland_runtime_settings"
    private const val KEY_BUFFER_MODE = "buffer_mode"
    private const val KEY_DESKTOP_SCALE = "desktop_scale_percent"

    fun savedBufferMode(context: Context): String {
        val prefs = context.applicationContext.getSharedPreferences(
            SETTINGS_PREFS,
            Context.MODE_PRIVATE
        )

        return prefs.getString(KEY_BUFFER_MODE, BUFFER_DMABUF)
            ?.takeIf { it == BUFFER_SHM || it == BUFFER_DMABUF }
            ?: BUFFER_DMABUF
    }

    fun savedDesktopScale(context: Context): Int {
        val prefs = context.applicationContext.getSharedPreferences(
            SETTINGS_PREFS,
            Context.MODE_PRIVATE
        )

        return prefs.getInt(KEY_DESKTOP_SCALE, 100)
            .coerceIn(100, 250)
    }

    private var remote: Messenger? = null

    private var bound = false
    private var binding = false

    private var appContext: Context? = null

    // Runtime state received from :wayland through IPC.
    var isRunning by mutableStateOf(false)
        private set

    var isConnected by mutableStateOf(false)
        private set

    var activeBufferMode by mutableStateOf<String?>(null)
        private set

    private val incomingHandler = Handler(
        Looper.getMainLooper()
    ) { msg ->

        when (msg.what) {

            WaylandForegroundService.MSG_STATE_CHANGED -> {

                isRunning = msg.data.getBoolean(
                    WaylandForegroundService.KEY_RUNNING,
                    false
                )

                activeBufferMode = msg.data.getString(
                    WaylandForegroundService.KEY_BUFFER_MODE
                )

                Log.d(
                    TAG,
                    "Remote state: running=$isRunning " +
                        "mode=$activeBufferMode"
                )

                true
            }

            else -> false
        }
    }

    private val local = Messenger(incomingHandler)

    private val connection = object : ServiceConnection {

        override fun onServiceConnected(
            name: ComponentName,
            service: IBinder
        ) {
            Log.i(TAG, "Connected to :wayland")

            binding = false
            bound = true

            remote = Messenger(service)
            isConnected = true

            // Subscribe to compositor runtime state.
            sendMessage(
                WaylandForegroundService.MSG_REGISTER
            )
        }

        override fun onServiceDisconnected(
            name: ComponentName
        ) {
            Log.w(TAG, "Wayland service disconnected")

            remote = null
            isConnected = false
            isRunning = false
            activeBufferMode = null

            // Android may reconnect automatically if still bound.
        }

        override fun onBindingDied(
            name: ComponentName
        ) {
            Log.w(TAG, "Wayland binding died")

            disconnect()

            appContext?.let { context ->
                connect(context)
            }
        }

        override fun onNullBinding(
            name: ComponentName
        ) {
            Log.w(TAG, "Wayland service returned null binding")

            disconnect()
        }
    }

    /**
     * Bind to the compositor service.
     *
     * This does not start the native compositor.
     */
    fun connect(context: Context) {

        if (bound || binding) {
            return
        }

        val app = context.applicationContext
        appContext = app

        val intent = Intent(
            app,
            WaylandForegroundService::class.java
        )

        binding = true

        try {
            bound = app.bindService(
                intent,
                connection,
                Context.BIND_AUTO_CREATE
            )

            if (!bound) {
                binding = false
                Log.w(TAG, "bindService returned false")
            }

        } catch (e: Exception) {
            binding = false
            bound = false

            Log.e(TAG, "Unable to bind Wayland service", e)
        }
    }

    /**
     * Release the IPC connection.
     *
     * Unbinding does not stop a started foreground service.
     */
    fun disconnect() {

        if (!bound && !binding) {
            return
        }

        sendMessage(
            WaylandForegroundService.MSG_UNREGISTER
        )

        try {
            appContext?.unbindService(connection)
        } catch (e: IllegalArgumentException) {
            Log.w(TAG, "Service already unbound", e)
        }

        remote = null

        bound = false
        binding = false

        isConnected = false
        isRunning = false
        activeBufferMode = null

        Log.d(TAG, "IPC connection released")
    }

    /**
     * Start the compositor in the service process.
     */
    fun start(
        context: Context,
        bufferMode: String = savedBufferMode(context),
        desktopScalePercent: Int = savedDesktopScale(context)
    ) {
        val app = context.applicationContext

        val mode = if (bufferMode == BUFFER_SHM) {
            BUFFER_SHM
        } else {
            BUFFER_DMABUF
        }

        val scale = desktopScalePercent.coerceIn(100, 250)

        // CONTEXT NOTE:
        // Main process hanya membaca settings dan meminta service start.
        // Native compositor tetap dimiliki process :wayland.
        Log.i(
            TAG,
            "Starting Wayland service: buffer=$mode scale=$scale%"
        )

        connect(app)

        WaylandForegroundService.start(
            app,
            mode,
            scale
        )
    }

    /**
     * Stop the foreground service and native compositor.
     */
    fun stop(context: Context) {

        WaylandForegroundService.stop(context)

        // Release the binding so Android can destroy the service.
        disconnect()
    }

    /**
     * Request a fresh runtime state from :wayland.
     */
    fun refreshState() {
        sendMessage(
            WaylandForegroundService.MSG_GET_STATE
        )
    }

    private fun sendMessage(what: Int) {

        val target = remote ?: return

        val message = Message.obtain(
            null,
            what
        ).apply {
            replyTo = local
        }

        try {
            target.send(message)
        } catch (e: RemoteException) {
            Log.w(TAG, "IPC send failed", e)

            remote = null
            isConnected = false
            isRunning = false
            activeBufferMode = null
        }
    }
}
