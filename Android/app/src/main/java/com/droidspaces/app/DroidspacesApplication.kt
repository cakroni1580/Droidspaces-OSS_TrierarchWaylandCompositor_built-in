package com.droidspaces.app

import android.app.Application
import android.system.Os
import com.topjohnwu.superuser.Shell
import com.droidspaces.app.util.SystemInfoManager
import com.droidspaces.app.util.PreferencesManager
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.launch

class DroidspacesApplication : Application() {
    // Use SupervisorJob to prevent child coroutine failures from cancelling the scope.
    // Private: only this class schedules onto it (avoids an app-wide unscoped launcher).
    private val applicationScope = CoroutineScope(SupervisorJob() + Dispatchers.Default)

    override fun onCreate() {
        super.onCreate()

        val processName = getCurrentProcessName()

        android.util.Log.i(
            "DroidspacesApplication",
            "Application initialized: process=$processName"
        )

        // Process Wayland hanya membutuhkan initialization native
        // yang bersifat umum. Lifecycle compositor dimiliki service.
        if (processName == "$packageName:wayland") {
            android.util.Log.i(
                "DroidspacesApplication",
                "Wayland process detected; skipping main process initialization"
            )
            return
        }
        // Initialize Shell early - critical for instant root checks
        // This is done synchronously to avoid any delay on first root access
        // This shared shell is for quick host reads only (a test -f, a cat of our own files):
        // one command that never returns blocks every caller behind it. Whatever can block
        // or changes something goes through Root, in util/RootExec.kt
        Shell.setDefaultBuilder(Shell.Builder.create().setFlags(Shell.FLAG_MOUNT_MASTER))

        // Set TMPDIR for native operations (if any)
        Os.setenv("TMPDIR", cacheDir.absolutePath, true)
        
        // Pre-load system info in parallel on boot (non-blocking)
        applicationScope.launch {
            SystemInfoManager.initialize(this@DroidspacesApplication)
        }
    }
    
    private fun getCurrentProcessName(): String {
        if (android.os.Build.VERSION.SDK_INT >=
            android.os.Build.VERSION_CODES.P
        ) {
            return getProcessName()
        }

        return try {
            java.io.File("/proc/self/cmdline")
                .readText()
                .substringBefore('\u0000')
                .trim()
        } catch (e: Exception) {
            android.util.Log.w(
                "DroidspacesApplication",
                "Cannot determine process name",
                e
            )

            packageName
        }
    }
}
