
package com.droidspaces.app.wayland

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.util.Log
import android.widget.Toast
import com.droidspaces.app.WaylandActivity
import java.util.concurrent.TimeUnit

class WaylandDisplayLauncherActivity : Activity() {

    companion object {
        private const val TAG = "WaylandDisplayLauncher"

        // CONTEXT: Sama dengan preference ControlPanelScreen.
        private const val PREFS_NAME = "wayland_compositor"
        private const val PREF_COMPOSITOR = "selected_compositor"

        private const val ZYGONE_BINARY = "/bin/zygone"
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        // CONTEXT: Selalu baca pilihan terbaru saat notification
        // atau shortcut ditekan, bukan saat notification dibuat.
        val prefs = applicationContext.getSharedPreferences(
            PREFS_NAME,
            Context.MODE_PRIVATE
        )

        val compositor = prefs.getString(
            PREF_COMPOSITOR,
            "trierarch"
        ) ?: "trierarch"

        Log.i(
            TAG,
            "Opening selected compositor=$compositor"
        )

        when (compositor) {
            "zygone" -> openZygone()
            "trierarch" -> openTrierarch()

            else -> {
                Log.w(TAG, "Unknown compositor=$compositor")
                showMessage("Unknown compositor: $compositor")
                finish()
            }
        }
    }

    private fun openTrierarch() {
        // CONTEXT NOTE:
        // Foreground service owns the native compositor lifecycle.
        // Never start JNI directly from the launcher process.
        try {
            WaylandForegroundService.start(
                context = this,
                bufferMode = WaylandBridge.savedBufferMode(this),
                desktopScalePercent = WaylandBridge.savedDesktopScale(this)
            )

            val intent = Intent(this, WaylandActivity::class.java).apply {
                flags = Intent.FLAG_ACTIVITY_NEW_TASK or
                        Intent.FLAG_ACTIVITY_REORDER_TO_FRONT
            }

            startActivity(intent)

        } catch (e: Exception) {
            Log.e(TAG, "Unable to start Trierarch display", e)
            showMessage("Unable to start Trierarch: ${e.message}")
        } finally {
            finish()
        }
    }

    private fun openZygone() {
        // CONTEXT: Jangan menjalankan root process di main thread.
        Thread {
            try {
                val binaryCheck = ProcessBuilder(
                    "su",
                    "-c",
                    "[ -f $ZYGONE_BINARY ] && [ -x $ZYGONE_BINARY ]"
                ).redirectErrorStream(true).start()

                binaryCheck.inputStream.bufferedReader().use {
                    it.readText()
                }

                if (binaryCheck.waitFor() != 0) {
                    showMessage("Zygone binary unavailable")
                    return@Thread
                }

                val status = ProcessBuilder(
                    "su",
                    "-c",
                    "$ZYGONE_BINARY status"
                ).redirectErrorStream(true).start()

                val output = status.inputStream.bufferedReader().use {
                    it.readText()
                }.trim()

                val exitCode = status.waitFor()

                Log.i(TAG, "Zygone status: exit=$exitCode output=$output")

                val running = exitCode == 0 &&
                    Regex(
                        """\brunning,\s*pid\s+\d+""",
                        RegexOption.IGNORE_CASE
                    ).containsMatchIn(output)

                if (!running) {
                    showMessage("Zygone compositor is not running")
                    return@Thread
                }

                // CONTEXT: Sama dengan command tombol Zygone di Control Panel.
                val process = ProcessBuilder(
                    "su",
                    "-c",
                    "exec $ZYGONE_BINARY show"
                ).redirectErrorStream(true).start()

                process.inputStream.bufferedReader().useLines { lines ->
                    lines.forEach { line ->
                        Log.i(TAG, "zygone: $line")
                    }
                }

                val result = process.waitFor()
                Log.i(TAG, "Zygone show exited: $result")

                if (result != 0) {
                    showMessage("Failed to open Zygone display ($result)")
                }

            } catch (e: Exception) {
                Log.e(TAG, "Zygone display launch failed", e)
                showMessage("Failed to launch Zygone: ${e.message}")
            } finally {
                runOnUiThread { finish() }
            }
        }.start()
    }

    private fun showMessage(message: String) {
        runOnUiThread {
            Toast.makeText(
                applicationContext,
                message,
                Toast.LENGTH_LONG
            ).show()
        }
    }
}
