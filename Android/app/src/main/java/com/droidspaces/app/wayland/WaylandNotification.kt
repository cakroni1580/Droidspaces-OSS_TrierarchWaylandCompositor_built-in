// BEFORE → AFTER
// BEFORE: Intent menuju WaylandActivity.
// AFTER : Intent menuju WaylandDisplayLauncherActivity.

package com.droidspaces.app.wayland

import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.os.Build
import androidx.core.app.NotificationCompat
import androidx.core.app.NotificationManagerCompat
import androidx.core.content.pm.ShortcutInfoCompat
import androidx.core.content.pm.ShortcutManagerCompat
import androidx.core.graphics.drawable.IconCompat
import com.droidspaces.app.R

object WaylandNotification {

    private const val CHANNEL_ID = "wayland"
    private const val NOTIFICATION_ID = 2001
    private const val SHORTCUT_ID = "wayland"

    private fun ensureChannel(context: Context) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return

        val nm = context.getSystemService(NotificationManager::class.java)

        val channel = NotificationChannel(
            CHANNEL_ID,
            "Wayland",
            NotificationManager.IMPORTANCE_LOW
        )

        nm.createNotificationChannel(channel)
    }

    /**
     * CONTEXT:
     * Satu dispatcher untuk notification dan dynamic shortcut.
     * Compositor ditentukan saat user menekan display.
     */
    private fun displayIntent(context: Context): Intent {
        return Intent(
            context,
            WaylandDisplayLauncherActivity::class.java
        ).apply {
            action = "com.droidspaces.app.OPEN_WAYLAND_DISPLAY"

            flags = Intent.FLAG_ACTIVITY_NEW_TASK or
                    Intent.FLAG_ACTIVITY_CLEAR_TOP or
                    Intent.FLAG_ACTIVITY_SINGLE_TOP
        }
    }

    fun show(context: Context) {
        val appContext = context.applicationContext

        ensureChannel(appContext)
        addShortcut(appContext)

        val pendingIntent = PendingIntent.getActivity(
            appContext,
            0,
            displayIntent(appContext),
            PendingIntent.FLAG_UPDATE_CURRENT or
                    PendingIntent.FLAG_IMMUTABLE
        )

        val notification = NotificationCompat.Builder(appContext, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_launcher_foreground)
            .setContentTitle("Wayland")
            .setContentText("Tap to open display")
            .setContentIntent(pendingIntent)
            .setOngoing(true)
            .setAutoCancel(false)
            .build()

        NotificationManagerCompat.from(appContext)
            .notify(NOTIFICATION_ID, notification)
    }

    private fun addShortcut(context: Context) {
        val shortcut = ShortcutInfoCompat.Builder(context, SHORTCUT_ID)
            .setShortLabel("Wayland")
            .setLongLabel("Open Wayland Display")
            .setIcon(
                IconCompat.createWithResource(
                    context,
                    R.drawable.ic_shortcut_desktop
                )
            )
            .setIntent(displayIntent(context))
            .build()

        ShortcutManagerCompat.addDynamicShortcuts(
            context,
            listOf(shortcut)
        )
    }

    fun hide(context: Context) {
        val appContext = context.applicationContext

        NotificationManagerCompat.from(appContext)
            .cancel(NOTIFICATION_ID)

        ShortcutManagerCompat.removeDynamicShortcuts(
            appContext,
            listOf(SHORTCUT_ID)
        )
    }
}
