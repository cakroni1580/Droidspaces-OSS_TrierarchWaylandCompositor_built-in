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
import android.os.PowerManager
import android.os.Messenger
import android.os.RemoteException
import android.util.Log

class WaylandForegroundService : Service() {
    private var wakeLock: PowerManager.WakeLock? = null

    companion object {
        private const val TAG = "WaylandService"

        private const val CHANNEL_ID = "wayland_service"
        private const val NOTIFICATION_ID = 2002
        private const val WAKE_LOCK_TAG =
           "Droidspaces:WaylandForegroundService"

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

    private fun acquireWakeLock() {
        val existing = wakeLock

        if (existing?.isHeld == true) {
            Log.d(TAG, "Wayland wake lock already held")
            return
        }

        try {
             val powerManager =
                 getSystemService(PowerManager::class.java)

             val lock = existing ?: powerManager.newWakeLock(
                 PowerManager.PARTIAL_WAKE_LOCK,
                 WAKE_LOCK_TAG
             ).apply {
                 setReferenceCounted(false)
             }

             lock.acquire()
             wakeLock = lock

             Log.i(TAG, "Wayland wake lock acquired")

         } catch (e: Exception) {
             Log.e(TAG, "Unable to acquire Wayland wake lock", e)
         }
     }

     private fun releaseWakeLock() {
         val lock = wakeLock ?: return

         try {
             if (lock.isHeld) {
                 lock.release()
                 Log.i(TAG, "Wayland wake lock released")
             }
         } catch (e: Exception) {
             Log.e(TAG, "Unable to release Wayland wake lock", e)
         } finally {
             wakeLock = null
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

         // Notification Wayland yang sudah ada.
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

                 acquireWakeLock()

                 startCompositor(mode, scale)
            }

             null -> {
                 Log.w(TAG, "Sticky service recovery")

                 val mode = WaylandBridge.savedBufferMode(
                     applicationContext
                 )

                 val scale = WaylandBridge.savedDesktopScale(
                     applicationContext
                 )

                 Log.i(
                     TAG,
                     "Recovering compositor: mode=$mode scale=$scale"
                 )

                  acquireWakeLock()

                  startCompositor(mode, scale)
             }

             else -> {
                 Log.w(TAG, "Unknown action: ${intent.action}")
             }
          }

          return if (WaylandBridge.isRunning) {

             Log.i(TAG, "Wayland service active, sticky=true")

             START_STICKY

         } else {

             // Startup gagal atau tidak ada compositor aktif.
             // Jangan meninggalkan wake lock.
             releaseWakeLock()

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

             /*
              * CONTEXT NOTE:
              * Start host terlebih dahulu.
              *
              * Controller menyiapkan:
              * files/pipewire-run/pipewire-0
              * files/pipewire-run/pulse/native
              *
              * Bind mount guest tetap ditangani pipewire.c.
              */
             PipeWireHostController.start(applicationContext)

             // JNI compositor tetap di process :wayland.
             WaylandBridge.start(
                 applicationContext,
                 bufferMode,
                 desktopScalePercent
             )

             Log.i(
                 TAG,
                 "Compositor running=${WaylandBridge.isRunning}"
             )

             if (WaylandBridge.isRunning) {
                 publishDisplayShortcut()
             } else {
                 // Cleanup jika compositor tidak berhasil start.
                 PipeWireHostController.stop()
             }

         } catch (e: Exception) {

             Log.e(TAG, "Compositor startup failed", e)

             PipeWireHostController.stop()

         } catch (e: LinkageError) {

             Log.e(TAG, "Native library initialization failed", e)

             PipeWireHostController.stop()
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

         /*
          * CONTEXT NOTE:
          * PipeWire tetap harus dihentikan meskipun
          * compositor sudah tidak aktif.
          */
         try {

             Log.i(TAG, "Stopping PipeWire host")

             PipeWireHostController.stop()

         } catch (e: Exception) {

             Log.e(TAG, "PipeWire shutdown failed", e)
         }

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

        try {
             stopCompositor()
         } finally {
             releaseWakeLock()

             clients.clear()

             stopForeground(STOP_FOREGROUND_REMOVE)

             super.onDestroy()
         }
    }
}
