package com.droidspaces.app.wayland

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.RemoteException
import android.util.Log

class WaylandForegroundService : Service() {

    companion object {
        private const val TAG = "WaylandService"

        private const val CHANNEL_ID = "wayland_service"
        private const val NOTIFICATION_ID = 2002

        private const val ACTION_START =
            "com.droidspaces.app.wayland.START"

        private const val ACTION_STOP =
            "com.droidspaces.app.wayland.STOP"

        private const val EXTRA_BUFFER_MODE = "buffer_mode"
        private const val EXTRA_DESKTOP_SCALE = "desktop_scale"

        // IPC commands
        const val MSG_REGISTER = 1
        const val MSG_UNREGISTER = 2
        const val MSG_GET_STATE = 3
        const val MSG_STATE_CHANGED = 4

        const val KEY_RUNNING = "running"
        const val KEY_BUFFER_MODE = "buffer_mode"

        /**
         * Start compositor through the foreground service.
         *
         * Native initialization must happen inside :wayland,
         * never directly from SettingsScreen.
         */
        fun start(
            context: Context,
            bufferMode: String = WaylandBridge.BUFFER_DMABUF,
            desktopScalePercent: Int = 100
        ) {
            val intent = Intent(
                context,
                WaylandForegroundService::class.java
            ).apply {
                action = ACTION_START

                putExtra(EXTRA_BUFFER_MODE, bufferMode)
                putExtra(EXTRA_DESKTOP_SCALE, desktopScalePercent)
            }

            Log.i(TAG, "Request start: mode=$bufferMode scale=$desktopScalePercent")

            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                context.startForegroundService(intent)
            } else {
                context.startService(intent)
            }
        }

        /**
         * Stop the service and its native compositor.
         *
         * onDestroy() owns the native shutdown.
         */
        fun stop(context: Context) {
            Log.i(TAG, "Request compositor stop")

            context.stopService(
                Intent(
                    context,
                    WaylandForegroundService::class.java
                )
            )
        }
    }

    // Clients belong to other Android processes.
    private val clients = mutableSetOf<Messenger>()

    private val ipcHandler = Handler(Looper.getMainLooper()) { msg ->
        when (msg.what) {

            MSG_REGISTER -> {
                msg.replyTo?.let { client ->
                    clients.add(client)
                    sendState(client)

                    Log.d(TAG, "IPC client registered")
                }
                true
            }

            MSG_UNREGISTER -> {
                msg.replyTo?.let { client ->
                    clients.remove(client)
                }
                true
            }

            MSG_GET_STATE -> {
                msg.replyTo?.let { client ->
                    sendState(client)
                }
                true
            }

            else -> false
        }
    }

    private val messenger = Messenger(ipcHandler)

    override fun onCreate() {
        super.onCreate()

        Log.i(TAG, "Service created, pid=${android.os.Process.myPid()}")

        createNotificationChannel()
    }

    override fun onBind(intent: Intent?): IBinder {
        Log.d(TAG, "IPC client connected")
        return messenger.binder
    }

    override fun onStartCommand(
        intent: Intent?,
        flags: Int,
        startId: Int
    ): Int {

        // Must enter foreground before native initialization.
        startForeground(
            NOTIFICATION_ID,
            buildNotification()
        )

        when (intent?.action) {

            ACTION_START -> {
                val mode = intent.getStringExtra(EXTRA_BUFFER_MODE)
                    ?: WaylandBridge.BUFFER_DMABUF

                val scale = intent.getIntExtra(
                    EXTRA_DESKTOP_SCALE,
                    100
                )

                startCompositor(mode, scale)
            }

            null -> {
                // START_STICKY recovery after Android recreates
                // the service following process termination.
                Log.w(TAG, "Sticky service recovery")

                startCompositor(
                    WaylandBridge.BUFFER_DMABUF,
                    100
                )
            }

            else -> {
                Log.w(TAG, "Unknown action: ${intent.action}")
            }
        }

        return if (WaylandBridge.isRunning) {
            START_STICKY
        } else {
            stopSelf(startId)
            START_NOT_STICKY
        }
    }

    private fun startCompositor(
        bufferMode: String,
        desktopScalePercent: Int
    ) {
        if (WaylandBridge.isRunning) {

            Log.i(TAG, "Compositor already running")

            // CONTEXT:
            // Pastikan shortcut tetap tersedia ketika service
            // menerima request start saat compositor sudah aktif.
            publishDisplayShortcut()

            broadcastState()
            return
        }

        Log.i(
            TAG,
            "Starting Trierarch: mode=$bufferMode " +
                "scale=$desktopScalePercent"
        )

        try {
            // JNI initialization tetap di process :wayland.
            WaylandBridge.start(
                applicationContext,
                bufferMode,
                desktopScalePercent
            )

            Log.i(
                TAG,
                "Compositor running=${WaylandBridge.isRunning}"
            )

            // CONTEXT:
            // Shortcut dipublikasikan setelah native compositor aktif.
            if (WaylandBridge.isRunning) {
                publishDisplayShortcut()
            }

        } catch (e: Exception) {
            Log.e(TAG, "Compositor startup failed", e)
        } catch (e: LinkageError) {
            Log.e(TAG, "Native library initialization failed", e)
        }

        broadcastState()
    }
    private fun publishDisplayShortcut() {
        try {
            WaylandNotification.addShortcut(applicationContext)

            Log.i(TAG, "Wayland display shortcut published")

        } catch (e: Exception) {
            Log.e(TAG, "Unable to publish Wayland shortcut", e)
        }
    }

    private fun stopCompositor() {

        if (WaylandBridge.isRunning) {

            Log.i(TAG, "Stopping Trierarch compositor")

            try {
                WaylandBridge.stop()
            } catch (e: Exception) {
                Log.e(TAG, "Compositor shutdown failed", e)
            }
        }

        // CONTEXT NOTE:
        // Cleanup shortcut ketika foreground service berhenti.
        // Bukan ketika SurfaceDestroyed atau WaylandActivity ditutup.
        try {
            WaylandNotification.removeShortcut(applicationContext)

            Log.i(TAG, "Wayland display shortcut removed")

        } catch (e: Exception) {
            Log.e(TAG, "Unable to remove Wayland shortcut", e)
        }

        broadcastState()
    }

    private fun sendState(client: Messenger) {
        val message = Message.obtain(
            null,
            MSG_STATE_CHANGED
        ).apply {
            data = Bundle().apply {
                putBoolean(
                    KEY_RUNNING,
                    WaylandBridge.isRunning
                )

                putString(
                    KEY_BUFFER_MODE,
                    WaylandBridge.activeBufferMode
                )
            }
        }

        try {
            client.send(message)
        } catch (e: RemoteException) {
            clients.remove(client)
            Log.d(TAG, "IPC client disconnected")
        }
    }

    private fun broadcastState() {
        // Copy because sendState() can remove dead clients.
        clients.toList().forEach { client ->
            sendState(client)
        }
    }

    private fun createNotificationChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) {
            return
        }

        val channel = NotificationChannel(
            CHANNEL_ID,
            "Wayland compositor",
            NotificationManager.IMPORTANCE_LOW
        ).apply {
            description = "Keeps the Wayland compositor running"
            setShowBadge(false)
        }

        val manager = getSystemService(
            NotificationManager::class.java
        )

        manager.createNotificationChannel(channel)
    }

    private fun buildNotification(): Notification {
        return WaylandNotification.build(this)
    }

    override fun onDestroy() {
        Log.i(TAG, "Service destroyed")

        stopCompositor()
        clients.clear()

        stopForeground(STOP_FOREGROUND_REMOVE)

        super.onDestroy()
    }
}
