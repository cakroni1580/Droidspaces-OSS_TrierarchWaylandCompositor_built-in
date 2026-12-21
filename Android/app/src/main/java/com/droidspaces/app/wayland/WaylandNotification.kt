

package com.droidspaces.app.wayland

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.os.Build
import android.util.Log
import androidx.core.app.NotificationCompat
import androidx.core.content.pm.ShortcutInfoCompat
import androidx.core.content.pm.ShortcutManagerCompat
import androidx.core.graphics.drawable.IconCompat
import com.droidspaces.app.R
import android.content.ComponentName
import com.droidspaces.app.MainActivity

object WaylandNotification {

    private const val TAG = "WaylandNotification"

    private const val CHANNEL_ID = "wayland"
    const val NOTIFICATION_ID = 2001
    private const val SHORTCUT_ID = "wayland"

    private fun ensureChannel(context: Context) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return

        val nm = context.getSystemService(
            NotificationManager::class.java
        )

        val channel = NotificationChannel(
            CHANNEL_ID,
            "Wayland",
            NotificationManager.IMPORTANCE_LOW
        )

        nm.createNotificationChannel(channel)
    }

    /**
     * CONTEXT NOTE:
     * Notification dan dynamic shortcut menggunakan dispatcher yang sama.
     *
     * Dispatcher menentukan compositor yang dipilih:
     * Trierarch atau Zygone.
     *
     * Jangan langsung membuka WaylandActivity dari notification.
     */
    private fun displayIntent(context: Context): Intent {
        return Intent(
            context.applicationContext,
            WaylandDisplayLauncherActivity::class.java
        ).apply {

            // CONTEXT: Notification dan shortcut tidak membawa
            // selected_compositor sebagai extra.
            //
            // Launcher membaca preference terbaru dari Control Panel
            // setiap kali intent diterima.

            action = "com.droidspaces.app.OPEN_WAYLAND_DISPLAY"

            flags = Intent.FLAG_ACTIVITY_NEW_TASK or
                    Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
    }

    /**
     * CONTEXT NOTE:
     * Hanya membangun Notification.
     *
     * WaylandForegroundService bertanggung jawab memanggil
     * startForeground(NOTIFICATION_ID, notification).
     *
     * Tidak menggunakan NotificationManager.notify() di sini.
     */
    fun build(context: Context): Notification {
        val appContext = context.applicationContext

        ensureChannel(appContext)

        val pendingIntent = PendingIntent.getActivity(
            appContext,
            0,
            displayIntent(appContext),
            PendingIntent.FLAG_UPDATE_CURRENT or
                    PendingIntent.FLAG_IMMUTABLE
        )

        return NotificationCompat.Builder(appContext, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_launcher_foreground)
            .setContentTitle("Wayland")
            .setContentText("Tap to open display")
            .setContentIntent(pendingIntent)
            .setOngoing(true)
            .setAutoCancel(false)
            .setOnlyAlertOnce(true)
            .setCategory(NotificationCompat.CATEGORY_SERVICE)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .build()
    }

    /**
     * CONTEXT NOTE:
     * Dipanggil setelah foreground service berhasil dimulai.
     *
     * Dynamic shortcut terpisah dari lifecycle notification.
     */
    fun addShortcut(context: Context) {
        val appContext = context.applicationContext

        val shortcut = ShortcutInfoCompat.Builder(
            appContext,
            SHORTCUT_ID
        )
            .setShortLabel("Wayland")
            .setLongLabel("Open Wayland Display")
            .setIcon(
                IconCompat.createWithResource(
                    appContext,
                    R.drawable.ic_shortcut_desktop
                )
            )
            .setIntent(displayIntent(appContext))
            .build()

        val added = ShortcutManagerCompat.addDynamicShortcuts(
            appContext,
            listOf(shortcut)
        )

        Log.i(TAG, "Wayland dynamic shortcut added=$added")
    }

    /**
     * CONTEXT NOTE:
     * Dipanggil saat foreground service dihentikan.
     *
     * Notification foreground dihapus melalui
     * Service.stopForeground(STOP_FOREGROUND_REMOVE).
     *
     * Fungsi ini hanya menghapus dynamic shortcut.
     */
    fun removeShortcut(context: Context) {
        val appContext = context.applicationContext

        ShortcutManagerCompat.removeDynamicShortcuts(
            appContext,
            listOf(SHORTCUT_ID)
        )

        Log.i(TAG, "Wayland dynamic shortcut removed")
    }
}
